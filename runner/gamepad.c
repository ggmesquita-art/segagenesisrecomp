/*
 * gamepad.c — SDL_GameController integration for the shared runner.
 *
 * See gamepad.h for the public API. We use SDL_GameController so a single code
 * path covers XInput (Xbox pads on Windows), HID (PS / Switch Pro), and SDL's
 * controller database.
 *
 * Two controllers by default; games may opt into up to six logical players in plug
 * order. Each player's button mask is resolved through g_input_map's rebindable
 * per-player bindings (set in the launcher), plus an always-on left-analog-stick
 * -> d-pad convenience. The quicksave / quickload / turbo shortcuts live on
 * player 0's shoulder / Back buttons, but only while player 0 is a 3-button pad
 * (6-button mode hands those buttons to Y / Z / Mode).
 */

#include "gamepad.h"
#include "input_map.h"

#include <SDL3/SDL.h>
#include <stdio.h>

static SDL_Gamepad *s_pad[INPUT_MAX_PLAYERS];
static SDL_JoystickID s_pad_jid[INPUT_MAX_PLAYERS] = { 0 };
static unsigned s_player_limit = 2;

/* Edge-triggered shoulder latches (consumed by main loop once per press). */
static int s_pending_save = 0;
static int s_pending_load = 0;

static void open_pad_id(SDL_JoystickID id)
{
    if (!id || !SDL_IsGamepad(id)) return;

    /* Don't open the same physical device twice (event + initial scan race). */
    for (int i = 0; i < INPUT_MAX_PLAYERS; i++) {
        if (s_pad[i] && s_pad_jid[i] == id) return;
    }

    /* Preserve other assignments on disconnect; fill the first empty slot. */
    int slot = -1;
    for (unsigned i = 0; i < s_player_limit; i++) if (!s_pad[i]) { slot = (int)i; break; }
    if (slot < 0) return;

    SDL_Gamepad *c = SDL_OpenGamepad(id);
    if (!c) {
        fprintf(stderr, "[gamepad] SDL_OpenGamepad(%u): %s\n",
                (unsigned)id, SDL_GetError());
        return;
    }
    SDL_JoystickID jid = SDL_GetGamepadID(c);
    for (int i = 0; i < INPUT_MAX_PLAYERS; i++) {
        if (s_pad[i] && s_pad_jid[i] == jid) { SDL_CloseGamepad(c); return; }
    }
    s_pad[slot]     = c;
    s_pad_jid[slot] = jid;
    fprintf(stderr, "[gamepad] P%d: %s\n", slot + 1, SDL_GetGamepadName(c));
}

static void close_pad_by_jid(SDL_JoystickID jid)
{
    for (int i = 0; i < INPUT_MAX_PLAYERS; i++) {
        if (s_pad[i] && s_pad_jid[i] == jid) {
            fprintf(stderr, "[gamepad] P%d removed: %s\n", i + 1,
                    SDL_GetGamepadName(s_pad[i]));
            SDL_CloseGamepad(s_pad[i]);
            s_pad[i]     = NULL;
            s_pad_jid[i] = 0;
            if (i == 0) s_pending_load = 0;
        }
    }
}

void gamepad_init(void)
{
    gamepad_init_players(2);
}

void gamepad_init_players(unsigned logical_players)
{
    s_player_limit = logical_players ? logical_players : 2;
    if (s_player_limit > INPUT_MAX_PLAYERS) s_player_limit = INPUT_MAX_PLAYERS;
    /* Walk the already-attached gamepads so pads plugged in before the window
     * opened still work without waiting for a re-plug. */
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    if (ids) {
        for (int i = 0; i < n; i++) open_pad_id(ids[i]);
        SDL_free(ids);
    }
}

void gamepad_shutdown(void)
{
    for (int i = 0; i < INPUT_MAX_PLAYERS; i++) {
        if (s_pad[i]) SDL_CloseGamepad(s_pad[i]);
        s_pad[i]     = NULL;
        s_pad_jid[i] = 0;
    }
    s_pending_save = 0;
    s_pending_load = 0;
    s_player_limit = 2;
}

void gamepad_handle_event(const SDL_Event *ev)
{
    if (!ev) return;
    if (gamepad_cancels_quickload(ev)) s_pending_load = 0;
    switch (ev->type) {
        case SDL_EVENT_GAMEPAD_ADDED:
            open_pad_id(ev->gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            close_pad_by_jid(ev->gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            /* Quicksave / quickload taps from player 1's shoulders — only when
             * P1 is a 3-button pad (6-button uses LB/RB for Y/Z). */
            if (g_input_map.pad_hotkeys &&
                s_pad[0] && ev->gbutton.which == s_pad_jid[0] &&
                g_input_map.p[0].pad_type != PAD_6BUTTON) {
                if (ev->gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)
                    s_pending_save = 1;
                else if (ev->gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER &&
                         !SDL_GetGamepadButton(s_pad[0], SDL_GAMEPAD_BUTTON_BACK))
                    s_pending_load = 1;
            }
            break;
        default:
            break;
    }
}

/* Deadzone (SDL axis units) for a player's analog sticks, from the launcher. */
static int player_deadzone(int player)
{
    int pct = g_input_map.p[player].deadzone_pct;
    if (pct < 0) pct = 0; else if (pct > 100) pct = 100;
    return pct * 32767 / 100;
}

static int bind_held(SDL_Gamepad *c, const GamepadBind *bind, int deadzone)
{
    if (!c) return 0;
    if (bind->kind == GP_BIND_BUTTON) {
        return SDL_GetGamepadButton(c, (SDL_GamepadButton)bind->code) ? 1 : 0;
    }
    if (bind->kind == GP_BIND_AXIS) {
        int v = SDL_GetGamepadAxis(c, (SDL_GamepadAxis)bind->code);
        return bind->axis_dir < 0 ? (v < -deadzone) : (v > deadzone);
    }
    return 0;
}

uint16_t gamepad_player_mask(int player)
{
    if (player < 0 || player >= INPUT_MAX_PLAYERS) return 0;
    SDL_Gamepad *c = s_pad[player];
    if (!c) return 0;

    const PlayerInput *pi = &g_input_map.p[player];
    const int dz = player_deadzone(player);
    uint16_t m = 0;

    for (int b = 0; b < GB_COUNT; b++) {
        /* In 3-button mode the X/Y/Z/Mode binds are inert. */
        if (pi->pad_type != PAD_6BUTTON && b >= GB_X) continue;
        if (bind_held(c, &pi->pad[b], dz))
            m |= input_button_bit((GenesisButton)b);
    }

    /* Always-on convenience: left analog stick -> d-pad directions. */
    int lx = SDL_GetGamepadAxis(c, SDL_GAMEPAD_AXIS_LEFTX);
    int ly = SDL_GetGamepadAxis(c, SDL_GAMEPAD_AXIS_LEFTY);
    if (lx < -dz) m |= input_button_bit(GB_LEFT);
    if (lx >  dz) m |= input_button_bit(GB_RIGHT);
    if (ly < -dz) m |= input_button_bit(GB_UP);
    if (ly >  dz) m |= input_button_bit(GB_DOWN);

    return m;
}

int gamepad_player_bind_held(int player, const GamepadBind *bind)
{
    if (player < 0 || player >= INPUT_MAX_PLAYERS || !bind) return 0;
    return bind_held(s_pad[player], bind, player_deadzone(player));
}

int gamepad_player_connected(int player)
{
    return player >= 0 && player < INPUT_MAX_PLAYERS && s_pad[player] &&
        SDL_GamepadConnected(s_pad[player]);
}

int gamepad_turbo_held(void)
{
    /* Player 1's Back/View button, 3-button mode only (6-button uses it for Mode). */
    if (!g_input_map.pad_hotkeys || !s_pad[0] ||
        g_input_map.p[0].pad_type == PAD_6BUTTON) return 0;
    return SDL_GetGamepadButton(s_pad[0], SDL_GAMEPAD_BUTTON_BACK);
}

uint32_t gamepad_overlay_mask(void)
{
    SDL_Gamepad *c = s_pad[0];
    if (!c) return 0;
    static const struct { SDL_GamepadButton button; uint32_t bit; } map[] = {
        { SDL_GAMEPAD_BUTTON_BACK, GP_OVERLAY_BACK },
        { SDL_GAMEPAD_BUTTON_RIGHT_STICK, GP_OVERLAY_R3 },
        { SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, GP_OVERLAY_RB },
        { SDL_GAMEPAD_BUTTON_DPAD_UP, GP_OVERLAY_UP },
        { SDL_GAMEPAD_BUTTON_DPAD_DOWN, GP_OVERLAY_DOWN },
        { SDL_GAMEPAD_BUTTON_DPAD_LEFT, GP_OVERLAY_LEFT },
        { SDL_GAMEPAD_BUTTON_DPAD_RIGHT, GP_OVERLAY_RIGHT },
        { SDL_GAMEPAD_BUTTON_SOUTH, GP_OVERLAY_A },
        { SDL_GAMEPAD_BUTTON_EAST, GP_OVERLAY_B },
        { SDL_GAMEPAD_BUTTON_WEST, GP_OVERLAY_X }
    };
    uint32_t mask = 0;
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; ++i)
        if (SDL_GetGamepadButton(c, map[i].button)) mask |= map[i].bit;
    return mask;
}

int gamepad_consume_quicksave(void)
{
    if (!s_pending_save) return 0;
    s_pending_save = 0;
    return 1;   /* slot 1 */
}

int gamepad_consume_quickload(void)
{
    if (!s_pending_load) return 0;
    s_pending_load = 0;
    return 1;   /* slot 1 */
}

int gamepad_quickload_held(void)
{
    return g_input_map.pad_hotkeys && gamepad_player_connected(0) &&
        g_input_map.p[0].pad_type != PAD_6BUTTON &&
        !SDL_GetGamepadButton(s_pad[0], SDL_GAMEPAD_BUTTON_BACK) &&
        SDL_GetGamepadButton(s_pad[0], SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
}

int gamepad_cancels_quickload(const SDL_Event *ev)
{
    if (!ev || !s_pad[0]) return 0;
    if (ev->type == SDL_EVENT_GAMEPAD_REMOVED)
        return ev->gdevice.which == s_pad_jid[0];
    if (ev->type != SDL_EVENT_GAMEPAD_BUTTON_DOWN && ev->type != SDL_EVENT_GAMEPAD_BUTTON_UP)
        return 0;
    return ev->gbutton.which == s_pad_jid[0] &&
        ((ev->type == SDL_EVENT_GAMEPAD_BUTTON_UP &&
          ev->gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) ||
         (ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
          ev->gbutton.button == SDL_GAMEPAD_BUTTON_BACK));
}
