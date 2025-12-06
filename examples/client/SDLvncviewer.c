/**
 * @example SDLvncviewer.c
 * Once built, you can run it via `SDLvncviewer <remote-host>`.
 */

#include <SDL3/SDL.h>
#define SDL_MAIN_USE_CALLBACKS
#include <SDL3/SDL_main.h>
#include <signal.h>
#include <time.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif
#include <rfb/rfbclient.h>

struct { int sdl; int rfb; } buttonMapping[]={
	{1, rfbButton1Mask},
	{2, rfbButton2Mask},
	{3, rfbButton3Mask},
	{4, rfbButton4Mask},
	{5, rfbButton5Mask},
	{0,0}
};

struct { char mask; int bits_stored; } utf8Mapping[]= {
	{0b00111111, 6},
	{0b01111111, 7},
	{0b00011111, 5},
	{0b00001111, 4},
	{0b00000111, 3},
	{0,0}
};

static int enableResizable = 1, viewOnly, listenLoop, buttonMask;
static int bpp = 32;
static rfbClient* cl;
static int s_argc;
static char** s_argv;
int sdlFlags;
SDL_Texture *sdlTexture;
SDL_Renderer *sdlRenderer;
SDL_Window *sdlWindow;
/* client's pointer position */
int x,y;

static int rightAltKeyDown, leftAltKeyDown;

static rfbBool resize(rfbClient* client) {
	int width=client->width,height=client->height,
		depth=client->format.bitsPerPixel;

	if (enableResizable)
		sdlFlags |= SDL_WINDOW_RESIZABLE;

	/* (re)create the surface used as the client's framebuffer */
	SDL_DestroySurface(rfbClientGetClientData(client, SDL_Init));
	/* XRGB8888 (no alpha channel) as the framebuffer pixels carry no alpha
           and SDL3 defaults alpha-format textures to SDL_BLENDMODE_BLEND which
           would render alpha=0 pixels black. */
	SDL_PixelFormat surfaceFormat = SDL_PIXELFORMAT_XRGB8888;
	if (depth == 8)
		surfaceFormat = SDL_PIXELFORMAT_RGB332;
	else if (depth == 16)
		surfaceFormat = SDL_PIXELFORMAT_RGB565;
	SDL_Surface* sdl=SDL_CreateSurface(width, height, surfaceFormat);
	if(!sdl)
	    rfbClientErr("resize: error creating surface: %s\n", SDL_GetError());

	rfbClientSetClientData(client, SDL_Init, sdl);
	client->frameBuffer=sdl->pixels;

	const SDL_PixelFormatDetails* sdlFormat=SDL_GetPixelFormatDetails(sdl->format);
	client->format.bitsPerPixel=depth;
	client->format.redShift=sdlFormat->Rshift;
	client->format.greenShift=sdlFormat->Gshift;
	client->format.blueShift=sdlFormat->Bshift;
	client->format.redMax=sdlFormat->Rmask>>client->format.redShift;
	client->format.greenMax=sdlFormat->Gmask>>client->format.greenShift;
	client->format.blueMax=sdlFormat->Bmask>>client->format.blueShift;
	SetFormatAndEncodings(client);

	/* create or resize the window */
	if(!sdlWindow) {
	    sdlWindow = SDL_CreateWindow(client->desktopName,
					 width,
					 height,
					 sdlFlags);
	    if(!sdlWindow)
		rfbClientErr("resize: error creating window: %s\n", SDL_GetError());
	    SDL_StartTextInput(sdlWindow);
	} else {
	    SDL_SetWindowSize(sdlWindow, width, height);
	}

	/* create the renderer if it does not already exist */
	if(!sdlRenderer) {
	    sdlRenderer = SDL_CreateRenderer(sdlWindow, NULL);
	    if(!sdlRenderer)
		rfbClientErr("resize: error creating renderer: %s\n", SDL_GetError());
	}
	/* this is a departure from the SDL1.2-based version, but more in the sense of a VNC viewer in keeeping aspect ratio */
	SDL_SetRenderLogicalPresentation(sdlRenderer, width, height, SDL_LOGICAL_PRESENTATION_LETTERBOX);

	/* (re)create the texture that sits in between the surface->pixels and the renderer */
	if(sdlTexture)
	    SDL_DestroyTexture(sdlTexture);
	sdlTexture = SDL_CreateTexture(sdlRenderer,
				       sdl->format,
				       SDL_TEXTUREACCESS_STREAMING,
				       width, height);
	if(!sdlTexture)
	    rfbClientErr("resize: error creating texture: %s\n", SDL_GetError());
	return TRUE;
}

static rfbKeySym SDL_key2rfbKeySym(SDL_KeyboardEvent* e) {
	rfbKeySym k = 0;
	SDL_Keycode sym = e->key;

	switch (sym) {
	case SDLK_BACKSPACE: k = XK_BackSpace; break;
	case SDLK_TAB: k = XK_Tab; break;
	case SDLK_CLEAR: k = XK_Clear; break;
	case SDLK_RETURN: k = XK_Return; break;
	case SDLK_PAUSE: k = XK_Pause; break;
	case SDLK_ESCAPE: k = XK_Escape; break;
	case SDLK_DELETE: k = XK_Delete; break;
	case SDLK_KP_0: k = XK_KP_0; break;
	case SDLK_KP_1: k = XK_KP_1; break;
	case SDLK_KP_2: k = XK_KP_2; break;
	case SDLK_KP_3: k = XK_KP_3; break;
	case SDLK_KP_4: k = XK_KP_4; break;
	case SDLK_KP_5: k = XK_KP_5; break;
	case SDLK_KP_6: k = XK_KP_6; break;
	case SDLK_KP_7: k = XK_KP_7; break;
	case SDLK_KP_8: k = XK_KP_8; break;
	case SDLK_KP_9: k = XK_KP_9; break;
	case SDLK_KP_PERIOD: k = XK_KP_Decimal; break;
	case SDLK_KP_DIVIDE: k = XK_KP_Divide; break;
	case SDLK_KP_MULTIPLY: k = XK_KP_Multiply; break;
	case SDLK_KP_MINUS: k = XK_KP_Subtract; break;
	case SDLK_KP_PLUS: k = XK_KP_Add; break;
	case SDLK_KP_ENTER: k = XK_KP_Enter; break;
	case SDLK_KP_EQUALS: k = XK_KP_Equal; break;
	case SDLK_UP: k = XK_Up; break;
	case SDLK_DOWN: k = XK_Down; break;
	case SDLK_RIGHT: k = XK_Right; break;
	case SDLK_LEFT: k = XK_Left; break;
	case SDLK_INSERT: k = XK_Insert; break;
	case SDLK_HOME: k = XK_Home; break;
	case SDLK_END: k = XK_End; break;
	case SDLK_PAGEUP: k = XK_Page_Up; break;
	case SDLK_PAGEDOWN: k = XK_Page_Down; break;
	case SDLK_F1: k = XK_F1; break;
	case SDLK_F2: k = XK_F2; break;
	case SDLK_F3: k = XK_F3; break;
	case SDLK_F4: k = XK_F4; break;
	case SDLK_F5: k = XK_F5; break;
	case SDLK_F6: k = XK_F6; break;
	case SDLK_F7: k = XK_F7; break;
	case SDLK_F8: k = XK_F8; break;
	case SDLK_F9: k = XK_F9; break;
	case SDLK_F10: k = XK_F10; break;
	case SDLK_F11: k = XK_F11; break;
	case SDLK_F12: k = XK_F12; break;
	case SDLK_F13: k = XK_F13; break;
	case SDLK_F14: k = XK_F14; break;
	case SDLK_F15: k = XK_F15; break;
	case SDLK_NUMLOCKCLEAR: k = XK_Num_Lock; break;
	case SDLK_CAPSLOCK: k = XK_Caps_Lock; break;
	case SDLK_SCROLLLOCK: k = XK_Scroll_Lock; break;
	case SDLK_RSHIFT: k = XK_Shift_R; break;
	case SDLK_LSHIFT: k = XK_Shift_L; break;
	case SDLK_RCTRL: k = XK_Control_R; break;
	case SDLK_LCTRL: k = XK_Control_L; break;
	case SDLK_RALT: k = XK_Alt_R; break;
	case SDLK_LALT: k = XK_Alt_L; break;
	case SDLK_LGUI: k = XK_Super_L; break;
	case SDLK_RGUI: k = XK_Super_R; break;
#if 0
	case SDLK_COMPOSE: k = XK_Compose; break;
#endif
	case SDLK_MODE: k = XK_Mode_switch; break;
	case SDLK_HELP: k = XK_Help; break;
	case SDLK_PRINTSCREEN: k = XK_Print; break;
	case SDLK_SYSREQ: k = XK_Sys_Req; break;
	default: break;
	}
	/* SDL_TEXTINPUT does not generate characters if ctrl is down, so handle those here */
        if (k == 0 && sym > 0x0 && sym < 0x100 && e->mod & SDL_KMOD_CTRL)
               k = sym;

	return k;
}

/* UTF-8 decoding is from https://rosettacode.org/wiki/UTF-8_encode_and_decode which is under GFDL 1.2 */
static rfbKeySym utf8char2rfbKeySym(const char chr[4]) {
	int bytes = strlen(chr);
	int shift = utf8Mapping[0].bits_stored * (bytes - 1);
	rfbKeySym codep = (*chr++ & utf8Mapping[bytes].mask) << shift;
	int i;
	for(i = 1; i < bytes; ++i, ++chr) {
		shift -= utf8Mapping[0].bits_stored;
		codep |= ((char)*chr & utf8Mapping[0].mask) << shift;
	}
	return codep;
}

static SDL_Rect updatedRect;
static rfbBool updatedRectValid = FALSE;

/* called per rect: only accumulate the pending region */
static void update(rfbClient* cl,int x,int y,int w,int h) {
	SDL_Rect r = {x,y,w,h};
	if (!updatedRectValid) {
		updatedRect = r;
		updatedRectValid = TRUE;
	} else {
		SDL_GetRectUnion(&r, &updatedRect, &updatedRect);
	}
}

/* called once per framebuffer update message: upload the accumulated region
   to the texture and present */
static void finished_update(rfbClient* cl) {
	SDL_Surface *sdl;
	if (!updatedRectValid)
		return;
	updatedRectValid = FALSE;
	sdl = rfbClientGetClientData(cl, SDL_Init);
	/* update texture from surface->pixels */
	int bytes_per_pixel = SDL_BYTESPERPIXEL(sdl->format);
	int pitch = cl->width * bytes_per_pixel;
	if(!SDL_UpdateTexture(sdlTexture, &updatedRect, sdl->pixels + updatedRect.y*pitch + updatedRect.x*bytes_per_pixel, pitch))
	    rfbClientErr("update: failed to update texture: %s\n", SDL_GetError());
	/* copy texture to renderer and show */
	if(!SDL_RenderClear(sdlRenderer))
	    rfbClientErr("update: failed to clear renderer: %s\n", SDL_GetError());
	if(!SDL_RenderTexture(sdlRenderer, sdlTexture, NULL, NULL))
	    rfbClientErr("update: failed to copy texture to renderer: %s\n", SDL_GetError());
	SDL_RenderPresent(sdlRenderer);
}

static void kbd_leds(rfbClient* cl, int value, int pad) {
	/* note: pad is for future expansion 0=unused */
	fprintf(stderr,"Led State= 0x%02X\n", value);
	fflush(stderr);
}

/* trivial support for textchat */
static void text_chat(rfbClient* cl, int value, char *text) {
	switch(value) {
	case rfbTextChatOpen:
		fprintf(stderr,"TextChat: We should open a textchat window!\n");
		TextChatOpen(cl);
		break;
	case rfbTextChatClose:
		fprintf(stderr,"TextChat: We should close our window!\n");
		break;
	case rfbTextChatFinished:
		fprintf(stderr,"TextChat: We should close our window!\n");
		break;
	default:
		fprintf(stderr,"TextChat: Received \"%s\"\n", text);
		break;
	}
	fflush(stderr);
}

#ifdef __MINGW32__
#define LOG_TO_FILE
#endif

#ifdef LOG_TO_FILE
#include <stdarg.h>
static void
log_to_file(const char *format, ...)
{
    FILE* logfile;
    static char* logfile_str=0;
    va_list args;
    char buf[256];
    time_t log_clock;

    if(!rfbEnableClientLogging)
      return;

    if(logfile_str==0) {
	logfile_str=getenv("VNCLOG");
	if(logfile_str==0)
	    logfile_str="vnc.log";
    }

    logfile=fopen(logfile_str,"a");

    va_start(args, format);

    time(&log_clock);
    strftime(buf, 255, "%d/%m/%Y %X ", localtime(&log_clock));
    fprintf(logfile,buf);

    vfprintf(logfile, format, args);
    fflush(logfile);

    va_end(args);
    fclose(logfile);
}
#endif


static void cleanup(rfbClient* cl)
{
  /*
    just in case we're running in listenLoop:
    close viewer window by restarting SDL video subsystem
  */
  SDL_QuitSubSystem(SDL_INIT_VIDEO);
  SDL_InitSubSystem(SDL_INIT_VIDEO);
  if(cl)
    rfbClientCleanup(cl);
}


/* map window (pixel) coordinates to framebuffer coordinates, taking the
   renderer's logical presentation (scaling/letterboxing) into account */
static void windowToFB(rfbClient* cl, float wx, float wy, int* fx, int* fy)
{
	float rx = wx, ry = wy;
	if (sdlRenderer)
		SDL_RenderCoordinatesFromWindow(sdlRenderer, wx, wy, &rx, &ry);
	*fx = (int)rx;
	*fy = (int)ry;
	if (*fx < 0) *fx = 0;
	if (*fy < 0) *fy = 0;
	if (*fx >= cl->width) *fx = cl->width - 1;
	if (*fy >= cl->height) *fy = cl->height - 1;
}

static rfbBool handleSDLEvent(rfbClient *cl, SDL_Event *e)
{
	switch(e->type) {
	case SDL_EVENT_WINDOW_EXPOSED:
	    SendFramebufferUpdateRequest(cl, 0, 0,
					cl->width, cl->height, FALSE);
	    break;
	case SDL_EVENT_WINDOW_RESIZED:
	    {
		/* SDL3 reports RESIZED in screen coordinates; use the pixel size to match mouse coordinates */
		int w, h;
		SDL_GetWindowSizeInPixels(sdlWindow, &w, &h);
		SendExtDesktopSize(cl, w, h);
	    }
	    break;
	case SDL_EVENT_WINDOW_FOCUS_GAINED:
	    if (SDL_HasClipboardText()) {
	        char *text = SDL_GetClipboardText();
	        if(text) {
		    rfbClientLog("sending clipboard text '%s'\n", text);
		    if(!SendClientCutTextUTF8(cl, text, strlen(text)))
		       SendClientCutText(cl, text, strlen(text));
		    SDL_free(text);
		}
	    }
	    break;
	case SDL_EVENT_WINDOW_FOCUS_LOST:
		if (rightAltKeyDown) {
			SendKeyEvent(cl, XK_Alt_R, FALSE);
			rightAltKeyDown = FALSE;
			rfbClientLog("released right Alt key\n");
		}
		if (leftAltKeyDown) {
			SendKeyEvent(cl, XK_Alt_L, FALSE);
			leftAltKeyDown = FALSE;
			rfbClientLog("released left Alt key\n");
		}
	    break;
	case SDL_EVENT_MOUSE_WHEEL:
	{
	        int steps, wheelX=(int)e->wheel.x, wheelY=(int)e->wheel.y;
	        if (viewOnly)
			break;

		if(wheelY > 0)
		    for(steps = 0; steps < wheelY; ++steps) {
			SendPointerEvent(cl, x, y, rfbButton4Mask);
			SendPointerEvent(cl, x, y, 0);
		    }
		if(wheelY < 0)
		    for(steps = 0; steps > wheelY; --steps) {
			SendPointerEvent(cl, x, y, rfbButton5Mask);
			SendPointerEvent(cl, x, y, 0);
		    }
		if(wheelX > 0)
		    for(steps = 0; steps < wheelX; ++steps) {
			SendPointerEvent(cl, x, y, 0b01000000);
			SendPointerEvent(cl, x, y, 0);
		    }
		if(wheelX < 0)
		    for(steps = 0; steps > wheelX; --steps) {
			SendPointerEvent(cl, x, y, 0b00100000);
			SendPointerEvent(cl, x, y, 0);
		    }
		break;
	}
	case SDL_EVENT_MOUSE_BUTTON_UP:
	case SDL_EVENT_MOUSE_BUTTON_DOWN:
	case SDL_EVENT_MOUSE_MOTION:
	{
		int state, i;
		if (viewOnly)
			break;

		if (e->type == SDL_EVENT_MOUSE_MOTION) {
			windowToFB(cl, e->motion.x, e->motion.y, &x, &y);
			state = e->motion.state;
		}
		else {
			windowToFB(cl, e->button.x, e->button.y, &x, &y);
			state = e->button.button;
			for (i = 0; buttonMapping[i].sdl; i++)
				if (state == buttonMapping[i].sdl) {
					state = buttonMapping[i].rfb;
					if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN)
						buttonMask |= state;
					else
						buttonMask &= ~state;
					break;
				}
		}
		SendPointerEvent(cl, x, y, buttonMask);
		buttonMask &= ~(rfbButton4Mask | rfbButton5Mask);
		break;
	}
	case SDL_EVENT_KEY_UP:
	case SDL_EVENT_KEY_DOWN:
		if (viewOnly)
			break;
		SendKeyEvent(cl, SDL_key2rfbKeySym(&e->key),
			e->type == SDL_EVENT_KEY_DOWN ? TRUE : FALSE);
		if (e->key.key == SDLK_RALT)
			rightAltKeyDown = e->type == SDL_EVENT_KEY_DOWN;
		if (e->key.key == SDLK_LALT)
			leftAltKeyDown = e->type == SDL_EVENT_KEY_DOWN;
		break;
	case SDL_EVENT_TEXT_INPUT:
                if (viewOnly)
			break;
		rfbKeySym sym = utf8char2rfbKeySym(e->text.text);
		SendKeyEvent(cl, sym, TRUE);
		SendKeyEvent(cl, sym, FALSE);
                break;
	case SDL_EVENT_QUIT:
                if(listenLoop)
		  {
		    cleanup(cl);
		    return FALSE;
		  }
		else
		  {
		    rfbClientCleanup(cl);
		    exit(0);
		  }
	default:
		rfbClientLog("ignore SDL event: 0x%x\n", e->type);
	}
	return TRUE;
}

static void got_selection_latin1(rfbClient *cl, const char *text, int len)
{
        rfbClientLog("received latin1 clipboard text '%s'\n", text);
        if(!SDL_SetClipboardText(text))
	    rfbClientErr("could not set received latin1 clipboard text: %s\n", SDL_GetError());
}

static void got_selection_utf8(rfbClient *cl, const char *buf, int len)
{
        rfbClientLog("received utf8 clipboard text '%s'\n", buf);
        if(!SDL_SetClipboardText(buf))
	    rfbClientErr("could not set received utf8 clipboard text: %s\n", SDL_GetError());
}


static int hex_to_bytes(const char *hex_str, unsigned char *bytes, size_t max_bytes) {
    size_t i = 0;
    size_t byte_index = 0;

    while (hex_str[i] != '\0' && byte_index < max_bytes) {
        // Skip colons
        if (hex_str[i] == ':') {
            i++;
            continue;
        }

        // Read two hex characters
        char hex_byte[3] = {hex_str[i], hex_str[i+1], '\0'};

        // Convert to byte
        unsigned char byte = (unsigned char)strtol(hex_byte, NULL, 16);
        bytes[byte_index++] = byte;

        // Move to next pair
        i += 2;
    }

    return byte_index;
}

#ifdef __EMSCRIPTEN__
/* DOM credential dialog; submit calls back into em_cred_submit() below.
   Real <input type=password> so it is masked. */
static char em_cred_user[RFB_BUF_SIZE];
static char em_cred_pass[RFB_BUF_SIZE];
static volatile int em_cred_done;
static volatile int em_cred_ok;

EMSCRIPTEN_KEEPALIVE
void em_cred_submit(int ok, const char* user, const char* pass) {
	snprintf(em_cred_user, sizeof(em_cred_user), "%s", user ? user : "");
	snprintf(em_cred_pass, sizeof(em_cred_pass), "%s", pass ? pass : "");
	em_cred_ok = ok;
	em_cred_done = 1;
}

/* the html shell provides Module.credDialog(need_user), which owns the dialog
   UI and calls em_submit_str() on submit; need_user=0 hides the user field */
EM_JS(void, em_cred_dialog, (int need_user), {
	if (!Module['credDialog'])
		abort('SDLvncviewer.html shell must provide Module.credDialog');
	Module['credDialog'](need_user);
});

/* show the credential dialog and park until the shell submits (ASYNCIFY
   lets emscripten_sleep yield to the browser); returns 1 on submit */
static int em_ask_cred(int need_user) {
	em_cred_done = 0;
	em_cred_dialog(need_user);
	while (!em_cred_done)
		emscripten_sleep(50);
	return em_cred_ok;
}

EM_JS(void, em_alert, (const char* msg), {
	window.alert(UTF8ToString(msg));
});

/* single-line text input (for non-secret values like the expected fingerprint) */
EM_JS(char*, em_prompt, (const char* msg), {
	var s = window.prompt(UTF8ToString(msg));
	return stringToNewUTF8(s === null ? "" : s);
});

EM_JS(int, em_confirm, (const char* msg), {
	return window.confirm(UTF8ToString(msg)) ? 1 : 0;
});

#endif

/* classic VNC auth (security type 2) goes through GetPassword, not
   GetCredential */
static char* get_password(rfbClient* cl) {
#ifdef __EMSCRIPTEN__
	/* under Emscripten the default ReadPassword would pop a bare
	   window.prompt via stdin — route through the shell's dialog */
	if (!em_ask_cred(0))
		return NULL;
	return strdup(em_cred_pass);
#else
	char* p = calloc(1, RFB_BUF_SIZE);
	if (!p)
		return NULL;
	fprintf(stderr, "Password: ");
	fflush(stderr);
	if (!fgets(p, RFB_BUF_SIZE, stdin)) {
		free(p);
		return NULL;
	}
	p[strcspn(p, "\n")] = 0;
	return p;
#endif
}

static rfbCredential* get_credential(rfbClient* cl, int credentialType){
    rfbCredential *c = calloc(1, sizeof(rfbCredential));

    if (c && credentialType == rfbCredentialTypeUser) {
        c->userCredential.username = malloc(RFB_BUF_SIZE);
        if (!c->userCredential.username) {
            free(c);
            return NULL;
        }
        c->userCredential.password = malloc(RFB_BUF_SIZE);
        if (!c->userCredential.password) {
            free(c->userCredential.username);
            free(c);
            return NULL;
        }

        rfbClientLog("username and password required for authentication!\n");
#ifdef __EMSCRIPTEN__
        if (!em_ask_cred(1)) {
            free(c->userCredential.username);
            free(c->userCredential.password);
            free(c);
            return NULL;
        }
        snprintf(c->userCredential.username, RFB_BUF_SIZE, "%s", em_cred_user);
        snprintf(c->userCredential.password, RFB_BUF_SIZE, "%s", em_cred_pass);
#else
        printf("user: ");
        fgets(c->userCredential.username, RFB_BUF_SIZE, stdin);
        printf("pass: ");
        fgets(c->userCredential.password, RFB_BUF_SIZE, stdin);

        /* remove trailing newlines */
        c->userCredential.username[strcspn(c->userCredential.username, "\n")] = 0;
        c->userCredential.password[strcspn(c->userCredential.password, "\n")] = 0;
#endif

        return c;
    }

    if (c && credentialType == rfbCredentialTypeX509) {
        // We do intentionally not give any cert files here,
        // only the fingerprint we expect in case there is a
        // self-signed cert.
        rfbClientLog("X.509 required for authentication!\n");
        c->x509Credential.x509ExpectedFingerprint = malloc(32);
        if (!c->x509Credential.x509ExpectedFingerprint) {
            free(c);
            return NULL;
        }

        char buf[RFB_BUF_SIZE];
        const char* fingerprint_prompt = "Expected SHA256 fingerprint of the server: ";
#ifdef __EMSCRIPTEN__
        char* fp = em_prompt(fingerprint_prompt);
        snprintf(buf, sizeof(buf), "%s", fp ? fp : "");
        free(fp);
#else
        printf("%s", fingerprint_prompt);
        fgets(buf, RFB_BUF_SIZE, stdin);
        /* remove trailing newline */
        buf[strcspn(buf, "\n")] = 0;
#endif
        // is a colon-separated hex string
        if (hex_to_bytes(buf, c->x509Credential.x509ExpectedFingerprint, 32) != 32) {
            fprintf(stderr, "Given SHA256 fingerprint has wrong length, not setting expected SHA256 fingerprint\n");
            free(c->x509Credential.x509ExpectedFingerprint);
            c->x509Credential.x509ExpectedFingerprint = NULL;
        }

        return c;
    }

    return NULL;
}

static int bytes_to_colon_hex(const uint8_t *bytes, size_t len, char *out_str, size_t out_str_size) {
    if (!bytes || !out_str) return -1;

    // Required buffer: len*3 - 1 + 1 = len*3
    if (out_str_size < len * 3) return -1;

    size_t pos = 0;
    for (size_t i = 0; i < len; i++) {
        if (i > 0) {
            out_str[pos++] = ':'; // add colon between bytes
        }
        pos += snprintf(out_str + pos, out_str_size - pos, "%02X", bytes[i]);
    }

    out_str[pos] = '\0'; // null-terminate
    return 0;
}

static rfbBool get_x509_cert_mismatch_decision(rfbClient *client,
                                               const char *remote_cert_subject,
                                               time_t remote_cert_valid_from,
                                               time_t remote_cert_valid_until,
                                               const uint8_t *remote_cert_sha256_fingerprint,
                                               size_t remote_cert_sha256_fingerprint_len) {
    char buf[RFB_BUF_SIZE];
    const char* mismatch_hdr = "Could not validate server certificate by system CA or known fingerprint — review details and accept?\n";

#ifdef __EMSCRIPTEN__
    char msg[RFB_BUF_SIZE * 2];
    char fp[RFB_BUF_SIZE];
    char from[RFB_BUF_SIZE], until[RFB_BUF_SIZE];
    bytes_to_colon_hex(remote_cert_sha256_fingerprint, remote_cert_sha256_fingerprint_len, fp, sizeof(fp));
    strftime(from, sizeof(from), "%Y-%m-%d %H:%M:%S UTC", gmtime(&remote_cert_valid_from));
    strftime(until, sizeof(until), "%Y-%m-%d %H:%M:%S UTC", gmtime(&remote_cert_valid_until));
    snprintf(msg, sizeof(msg),
             "%sSubject: %s\nValid From: %s\nValid Until: %s\nSHA-256 Fingerprint: %s\nTrust?",
             mismatch_hdr, remote_cert_subject, from, until, fp);
    return em_confirm(msg);
#else
    printf("%s", mismatch_hdr);
    printf("Subject: %s\n", remote_cert_subject);

    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S UTC", gmtime(&remote_cert_valid_from));
    printf("Valid From: %s\n", buf);

    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S UTC", gmtime(&remote_cert_valid_until));
    printf("Valid Until: %s\n", buf);

    bytes_to_colon_hex(remote_cert_sha256_fingerprint, remote_cert_sha256_fingerprint_len, buf, RFB_BUF_SIZE);

    printf("SHA-256 Fingerprint: %s\n", buf);

    // User knows expected fingerprint
    printf("Trust? y/n: ");
    char answer[RFB_BUF_SIZE];
    fgets(answer, RFB_BUF_SIZE, stdin);
    return answer[0] == 'y';
#endif
}


SDL_AppResult SDL_AppInit(void** appstate, int argc, char** argv) {
	int i, j;

#ifdef LOG_TO_FILE
	rfbClientLog=rfbClientErr=log_to_file;
#endif

	for (i = 1, j = 1; i < argc; i++)
		if (!strcmp(argv[i], "-viewonly"))
			viewOnly = 1;
		else if (!strcmp(argv[i], "-resizable"))
			enableResizable = 1;
		else if (!strcmp(argv[i], "-no-resizable"))
			enableResizable = 0;
		else if (!strcmp(argv[i], "-listen")) {
		        listenLoop = 1;
			argv[i] = "-listennofork";
                        ++j;
		}
		else if (!strcmp(argv[i], "-8"))
                        bpp = 8;
		else if (!strcmp(argv[i], "-16"))
                        bpp = 16;
		else if (!strcmp(argv[i], "-32"))
                        bpp = 32;
		else {
			if (i != j)
				argv[j] = argv[i];
			j++;
		}
	argc = j;

	if(!SDL_Init(SDL_INIT_VIDEO))
		rfbClientErr("SDL_Init failed: %s\n", SDL_GetError());
	atexit(SDL_Quit);
	signal(SIGINT, exit);

	s_argc = argc;
	s_argv = argv;
	return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppIterate(void* appstate) {
	int i;

	if(!cl) {
		/* initial connect, or in listen mode: wait for the next
		   incoming connection */
		if (bpp == 8)
			cl = rfbGetClient(2,3,1);
		else if (bpp == 16)
			cl = rfbGetClient(5,3,2);
		else
			cl = rfbGetClient(8,3,4);
		cl->MallocFrameBuffer=resize;
		cl->canHandleNewFBSize = TRUE;
		cl->GotFrameBufferUpdate=update;
		cl->FinishedFrameBufferUpdate=finished_update;
		cl->HandleKeyboardLedState=kbd_leds;
		cl->HandleTextChat=text_chat;
		/* two different cut text handlers here for demo purposes, you
		   might as well use the same callback for both if it doesn't
		   matter for your application */
		cl->GotXCutText = got_selection_latin1;
		cl->GotXCutTextUTF8 = got_selection_utf8;
		cl->GetPassword = get_password;
		cl->GetCredential = get_credential;
		cl->GetX509CertFingerprintMismatchDecision = get_x509_cert_mismatch_decision;
		cl->listenPort = LISTEN_PORT_OFFSET;
		cl->listen6Port = LISTEN_PORT_OFFSET;
		if(!rfbInitClient(cl,&s_argc,s_argv))
		  {
		    /* rfbInitClient has already freed the client struct */
		    cleanup(NULL);
		    cl = NULL;
#ifdef __EMSCRIPTEN__
		    em_alert("Connection failed");
#endif
		    return listenLoop ? SDL_APP_CONTINUE : SDL_APP_FAILURE;
		  }
#ifdef __EMSCRIPTEN__
		/* On Emscripten, SDL_AppIterate() is not a loop but a callback the
		   browser calls, by default once per display frame via
		   requestAnimationFrame. That suits apps that render in there, but here
		   it drives the RFB state machine instead, drawing is only a side
		   effect of a completed update which the browser shows at its next
		   paint anyway. So iterate as soon as possible instead.
                   NB this does not spin: an iteration without data suspends in WaitForMessage().
                   Set here, after rfbInitClient(), because the main loop only exists once
                   SDL_AppInit() returned, and creating the renderer in resize() changes the
                   timing via the GL swap interval. */
		emscripten_set_main_loop_timing(EM_TIMING_SETIMMEDIATE, 0);
#endif
		return SDL_APP_CONTINUE;
	}

	/* Wait up to 10ms (the timeout is in microseconds). Arriving server
	   data ends the wait at once. NB that Emscripten rounds select()
	   timeouts down to whole milliseconds. */
	i = WaitForMessage(cl, 10000);
	if(i < 0 || (i && !HandleRFBServerMessage(cl))) {
		cleanup(cl);
		cl = NULL;
		return listenLoop ? SDL_APP_CONTINUE : SDL_APP_SUCCESS;
	}
	return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppEvent(void* appstate, SDL_Event* e) {
	if(!cl)
		return SDL_APP_CONTINUE;
	/*
	  handleSDLEvent() returns 0 if user requested window close.
	  In this case, handleSDLEvent() will have called cleanup().
	*/
	if(!handleSDLEvent(cl, e)) {
		cl = NULL;
		return SDL_APP_SUCCESS;
	}
	return SDL_APP_CONTINUE;
}

void SDL_AppQuit(void* appstate, SDL_AppResult result) {
	cleanup(cl);
	cl = NULL;
}
