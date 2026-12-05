/* SNES Recomp Studio: SDL2 front end (window, sound, keyboard and pads). */
#include <SDL.h>
#include "snes.h"
#include "snesrt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define snes_chdir _chdir
#else
#include <unistd.h>
#define snes_chdir chdir
#endif

/* pad bits: 15 B, 14 Y, 13 Select, 12 Start, 11 Up, 10 Down, 9 Left, 8 Right, 7 A, 6 X, 5 L, 4 R */
static uint16_t keyboard_pad(void) {
    const Uint8* k = SDL_GetKeyboardState(NULL);
    uint16_t b = 0;
    if (k[SDL_SCANCODE_Z]) b |= 0x8000;
    if (k[SDL_SCANCODE_A]) b |= 0x4000;
    if (k[SDL_SCANCODE_RSHIFT] || k[SDL_SCANCODE_BACKSPACE] || k[SDL_SCANCODE_TAB]) b |= 0x2000;
    if (k[SDL_SCANCODE_RETURN]) b |= 0x1000;
    if (k[SDL_SCANCODE_UP]) b |= 0x0800;
    if (k[SDL_SCANCODE_DOWN]) b |= 0x0400;
    if (k[SDL_SCANCODE_LEFT]) b |= 0x0200;
    if (k[SDL_SCANCODE_RIGHT]) b |= 0x0100;
    if (k[SDL_SCANCODE_X]) b |= 0x0080;
    if (k[SDL_SCANCODE_S]) b |= 0x0040;
    if (k[SDL_SCANCODE_Q]) b |= 0x0020;
    if (k[SDL_SCANCODE_W]) b |= 0x0010;
    return b;
}

static uint16_t pad_buttons(SDL_GameController* c) {
    if (!c) return 0;
    uint16_t b = 0;
    /* by position: the bottom button is B, the right one A (as on a SNES pad) */
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_A)) b |= 0x8000;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_X)) b |= 0x4000;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_BACK)) b |= 0x2000;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_START)) b |= 0x1000;
    const int ax = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX), ay = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY);
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_DPAD_UP) || ay < -16000) b |= 0x0800;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_DPAD_DOWN) || ay > 16000) b |= 0x0400;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_DPAD_LEFT) || ax < -16000) b |= 0x0200;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_DPAD_RIGHT) || ax > 16000) b |= 0x0100;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_B)) b |= 0x0080;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_Y)) b |= 0x0040;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_LEFTSHOULDER) || SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16000) b |= 0x0020;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) || SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16000) b |= 0x0010;
    return b;
}

/* SNESRS_INPUT="frame:hex,frame:hex" presses buttons from a frame on (tests) */
static uint16_t scripted_input(uint64_t frame) {
    static const char* s = NULL; static int read = 0;
    if (!read) { s = getenv("SNESRS_INPUT"); read = 1; }
    if (!s) return 0;
    uint16_t b = 0;
    const char* p = s;
    while (*p) {
        unsigned long f = strtoul(p, (char**)&p, 10);
        if (*p != ':') break;
        p++;
        unsigned long v = strtoul(p, (char**)&p, 16);
        if (frame >= f) b = (uint16_t)v;
        if (*p == ',') p++;
    }
    return b;
}

static void write_ppm(const char* path) {
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n256 224\n255\n");
    for (int i = 0; i < 256 * 224; i++) {
        const uint32_t c = snes_frame[i];
        const uint8_t rgb[3] = { (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

int main(int argc, char** argv) {
    char rom[1024];
    { char* base = SDL_GetBasePath(); if (base) { if (argc <= 1) { if (snes_chdir(base) != 0) {} } SDL_free(base); } }
    if (argc > 1) snprintf(rom, sizeof(rom), "%s", argv[1]);
    else snprintf(rom, sizeof(rom), "game.sfc");
    snes_interp_only = getenv("SNESRS_INTERP") != NULL;
    const char* hl = getenv("SNESRS_HEADLESS");
    const int headless = hl ? atoi(hl) : 0;
    if (!snes_init(rom)) return 1;

    if (headless) {
        for (int i = 0; i < headless; i++) { snes_pad[0] = scripted_input((uint64_t)i); snes_run_frame(); int16_t tmp[8192]; while (apu_take_samples(tmp, 4096)) {} }
        write_ppm("snesrs_frame.ppm");
        uint32_t h = 2166136261u;
        for (int i = 0; i < 256 * 224; i++) { h ^= snes_frame[i]; h *= 16777619u; }
        FILE* hf = fopen("snesrs_headless.txt", "w");
        if (hf) { fprintf(hf, "frames=%d blocks=%llu interp=%llu framehash=%08x\n", headless, (unsigned long long)snes_stat_blocks, (unsigned long long)snes_stat_interp, h); fclose(hf); }
        printf("frames=%d blocks=%llu interp=%llu framehash=%08x\n", headless, (unsigned long long)snes_stat_blocks, (unsigned long long)snes_stat_interp, h);
        snes_write_misses();
        return 0;
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) { fprintf(stderr, "[SNESRS] SDL: %s\n", SDL_GetError()); return 1; }
    char title[256];
    snprintf(title, sizeof(title), "%s - SNES Recomp Studio", snesrs_title);
    SDL_Window* win = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 292 * 3, 224 * 3, SDL_WINDOW_RESIZABLE);
    SDL_Renderer* ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, 0);
    SDL_RenderSetLogicalSize(ren, 292 * 3, 224 * 3); /* 8:7 pixels, 4:3 picture like a TV */
    SDL_Texture* tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 256, 224);
    SDL_AudioSpec want = { 0 }, have;
    want.freq = 32000; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 512;
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (dev) SDL_PauseAudioDevice(dev, 0);
    SDL_GameController* pads[2] = { NULL, NULL };
    int fullscreen = 0, running = 1;
    uint64_t frames = 0;
    uint64_t next = SDL_GetPerformanceCounter();
    const double freq = (double)SDL_GetPerformanceFrequency();
    const double fps = cart.region_pal ? 50.007 : 60.0988;
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = 0;
            else if (e.type == SDL_CONTROLLERDEVICEADDED) {
                for (int i = 0; i < 2; i++) if (!pads[i]) { pads[i] = SDL_GameControllerOpen(e.cdevice.which); break; }
            } else if (e.type == SDL_CONTROLLERDEVICEREMOVED) {
                for (int i = 0; i < 2; i++) if (pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[i])) == e.cdevice.which) { SDL_GameControllerClose(pads[i]); pads[i] = NULL; }
            } else if (e.type == SDL_KEYDOWN && !e.key.repeat) {
                if (e.key.keysym.sym == SDLK_F11 || (e.key.keysym.sym == SDLK_RETURN && (e.key.keysym.mod & KMOD_ALT))) {
                    fullscreen = !fullscreen;
                    SDL_SetWindowFullscreen(win, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                } else if (e.key.keysym.sym == SDLK_F5) snes_reset();
                else if (e.key.keysym.sym == SDLK_ESCAPE && fullscreen) { fullscreen = 0; SDL_SetWindowFullscreen(win, 0); }
            }
        }
        snes_pad[0] = (uint16_t)(keyboard_pad() | pad_buttons(pads[0]) | scripted_input(frames));
        snes_pad[1] = pad_buttons(pads[1]);
        snes_run_frame();
        frames++;
        if (frames % 120 == 0) snes_write_misses();
        if (frames % 600 == 0) snes_save_sram();
        int16_t samples[4096 * 2];
        size_t n = apu_take_samples(samples, 4096);
        if (dev && n && SDL_GetQueuedAudioSize(dev) < 32000 / 10 * 4 * 2) SDL_QueueAudio(dev, samples, (Uint32)(n * 4));
        SDL_UpdateTexture(tex, NULL, snes_frame, 256 * 4);
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);
        next += (uint64_t)(freq / fps);
        const uint64_t now = SDL_GetPerformanceCounter();
        if (now < next) SDL_Delay((Uint32)((next - now) * 1000.0 / freq));
        else if (now - next > freq / 4) next = now;
    }
    snes_write_misses();
    snes_save_sram();
    SDL_Quit();
    return 0;
}
