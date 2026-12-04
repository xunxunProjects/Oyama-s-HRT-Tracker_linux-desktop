#define _GNU_SOURCE

#include "oyama/security/panic.h"

#include "oyama/vault.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

#if defined(OYAMA_PANIC_X11)
#include <strings.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <pthread.h>
#include <unistd.h>
#endif

struct oyama_panic {
    oyama_panic_cb cb;
    void *user_data;
    char hotkey[64];
    int started;
#if defined(OYAMA_PANIC_X11)
    Display *display;
    Window root;
    int keycode;
    unsigned int modifiers;
    pthread_t thread;
    int thread_running;
    volatile int stop_flag;
#endif
};

int oyama_panic_create(oyama_panic **out, oyama_error *err) {
    oyama_panic *p;
    if (out == NULL) {
        if (err != NULL) {
            err->code = OYAMA_VAULT_ERR_INVALID_ARGUMENT;
            snprintf(err->message, sizeof(err->message), "invalid panic argument");
        }
        return OYAMA_VAULT_ERR_INVALID_ARGUMENT;
    }
    *out = NULL;
    p = calloc(1, sizeof(*p));
    if (p == NULL) {
        if (err != NULL) {
            err->code = OYAMA_VAULT_ERR_NOMEM;
            snprintf(err->message, sizeof(err->message), "out of memory");
        }
        return OYAMA_VAULT_ERR_NOMEM;
    }
    *out = p;
    if (err != NULL) {
        err->code = OYAMA_VAULT_OK;
        err->message[0] = '\0';
    }
    return OYAMA_VAULT_OK;
}

void oyama_panic_set_callback(oyama_panic *panic, oyama_panic_cb cb,
                              void *user_data) {
    if (panic == NULL) {
        return;
    }
    panic->cb = cb;
    panic->user_data = user_data;
}

int oyama_panic_set_hotkey(oyama_panic *panic, const char *accelerator) {
    if (panic == NULL || accelerator == NULL || accelerator[0] == '\0') {
        return OYAMA_VAULT_ERR_INVALID_ARGUMENT;
    }
    snprintf(panic->hotkey, sizeof(panic->hotkey), "%s", accelerator);
    return OYAMA_VAULT_OK;
}

#if defined(OYAMA_PANIC_X11)
static int panic_x_error = 0;
static int panic_x_threads_ready = 0;

static int panic_error_handler(Display *display, XErrorEvent *event) {
    (void)display;
    (void)event;
    panic_x_error = 1;
    return 0;
}

static const unsigned int kLockMasks[] = {0, LockMask, Mod2Mask,
                                          LockMask | Mod2Mask};

static int panic_parse_hotkey(Display *display, const char *accelerator,
                              int *keycode, unsigned int *modifiers) {
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "%s", accelerator);
    unsigned int mods = 0;
    char *key_name = NULL;
    char *save = NULL;
    for (char *token = strtok_r(buffer, "+", &save); token != NULL;
         token = strtok_r(NULL, "+", &save)) {
        while (*token == ' ' || *token == '\t') {
            ++token;
        }
        char *end = token + strlen(token);
        while (end > token && (end[-1] == ' ' || end[-1] == '\t')) {
            *--end = '\0';
        }
        if (*token == '\0') {
            continue;
        }
        if (strcasecmp(token, "ctrl") == 0 ||
            strcasecmp(token, "control") == 0) {
            mods |= ControlMask;
        } else if (strcasecmp(token, "alt") == 0) {
            mods |= Mod1Mask;
        } else if (strcasecmp(token, "shift") == 0) {
            mods |= ShiftMask;
        } else if (strcasecmp(token, "super") == 0 ||
                   strcasecmp(token, "meta") == 0) {
            mods |= Mod4Mask;
        } else {
            if (key_name != NULL) {
                return OYAMA_VAULT_ERR_INVALID_ARGUMENT;
            }
            key_name = token;
        }
    }
    if (key_name == NULL || *key_name == '\0') {
        return OYAMA_VAULT_ERR_INVALID_ARGUMENT;
    }
    KeySym symbol = NoSymbol;
    if (strcasecmp(key_name, "escape") == 0) {
        symbol = XK_Escape;
    } else if (strcasecmp(key_name, "space") == 0) {
        symbol = XK_space;
    } else if (strcasecmp(key_name, "return") == 0) {
        symbol = XK_Return;
    } else if (strcasecmp(key_name, "tab") == 0) {
        symbol = XK_Tab;
    } else if (strcasecmp(key_name, "backspace") == 0) {
        symbol = XK_BackSpace;
    } else if (strcasecmp(key_name, "delete") == 0) {
        symbol = XK_Delete;
    } else if (strlen(key_name) == 1) {
        symbol = XStringToKeysym(key_name);
    } else {
        char name[64];
        name[0] = (char)toupper((unsigned char)key_name[0]);
        snprintf(name + 1, sizeof(name) - 1, "%s", key_name + 1);
        symbol = XStringToKeysym(name);
        if (symbol == NoSymbol) {
            symbol = XStringToKeysym(key_name);
        }
    }
    if (symbol == NoSymbol) {
        return OYAMA_VAULT_ERR_UNSUPPORTED;
    }
    const KeyCode code = XKeysymToKeycode(display, symbol);
    if (code == 0) {
        return OYAMA_VAULT_ERR_UNSUPPORTED;
    }
    *keycode = (int)code;
    *modifiers = mods;
    return OYAMA_VAULT_OK;
}

static void panic_ungrab(oyama_panic *panic) {
    if (panic->display == NULL) {
        return;
    }
    XErrorHandler previous = XSetErrorHandler(panic_error_handler);
    for (size_t i = 0; i < sizeof(kLockMasks) / sizeof(kLockMasks[0]); ++i) {
        XUngrabKey(panic->display, panic->keycode,
                   panic->modifiers | kLockMasks[i], panic->root);
    }
    XCloseDisplay(panic->display);
    XSetErrorHandler(previous);
    panic->display = NULL;
}

static void *panic_thread(void *arg) {
    oyama_panic *p = arg;
    XEvent ev;
    while (!__atomic_load_n(&p->stop_flag, __ATOMIC_ACQUIRE)) {
        if (XPending(p->display) > 0) {
            XNextEvent(p->display, &ev);
            if (ev.type == KeyPress &&
                ev.xkey.keycode == (unsigned int)p->keycode &&
                p->cb != NULL) {
                p->cb(p->user_data);
            }
        } else {
            usleep(10000);
        }
    }
    return NULL;
}
#endif

int oyama_panic_start(oyama_panic *panic) {
    if (panic == NULL) {
        return OYAMA_VAULT_ERR_INVALID_ARGUMENT;
    }
    if (panic->started) {
        return OYAMA_VAULT_OK;
    }
#if defined(OYAMA_PANIC_X11)
    if (panic->hotkey[0] == '\0') {
        snprintf(panic->hotkey, sizeof(panic->hotkey), "ctrl+alt+escape");
    }
    if (!panic_x_threads_ready) {
        (void)XInitThreads();
        panic_x_threads_ready = 1;
    }
    panic->display = XOpenDisplay(NULL);
    if (panic->display == NULL) {
        return OYAMA_VAULT_ERR_UNSUPPORTED;
    }
    panic->root = DefaultRootWindow(panic->display);
    if (panic_parse_hotkey(panic->display, panic->hotkey, &panic->keycode,
                           &panic->modifiers) != OYAMA_VAULT_OK) {
        XCloseDisplay(panic->display);
        panic->display = NULL;
        return OYAMA_VAULT_ERR_UNSUPPORTED;
    }
    panic_x_error = 0;
    XErrorHandler previous = XSetErrorHandler(panic_error_handler);
    for (size_t i = 0; i < sizeof(kLockMasks) / sizeof(kLockMasks[0]); ++i) {
        XGrabKey(panic->display, panic->keycode,
                 panic->modifiers | kLockMasks[i], panic->root, True,
                 GrabModeAsync, GrabModeAsync);
    }
    XSync(panic->display, False);
    XSetErrorHandler(previous);
    if (panic_x_error) {
        panic_ungrab(panic);
        return OYAMA_VAULT_ERR_UNSUPPORTED;
    }
    panic->stop_flag = 0;
    panic->thread_running = 1;
    if (pthread_create(&panic->thread, NULL, panic_thread, panic) != 0) {
        panic->thread_running = 0;
        panic_ungrab(panic);
        return OYAMA_VAULT_ERR_CALLBACK;
    }
    panic->started = 1;
    return OYAMA_VAULT_OK;
#else
    return OYAMA_VAULT_ERR_UNSUPPORTED;
#endif
}

int oyama_panic_stop(oyama_panic *panic) {
    if (panic == NULL) {
        return OYAMA_VAULT_ERR_INVALID_ARGUMENT;
    }
    if (!panic->started) {
        return OYAMA_VAULT_OK;
    }
#if defined(OYAMA_PANIC_X11)
    if (panic->thread_running) {
        __atomic_store_n(&panic->stop_flag, 1, __ATOMIC_RELEASE);
        pthread_join(panic->thread, NULL);
        panic->thread_running = 0;
    }
    if (panic->display != NULL) {
        panic_ungrab(panic);
    }
#endif
    panic->started = 0;
    return OYAMA_VAULT_OK;
}

void oyama_panic_destroy(oyama_panic *panic) {
    if (panic == NULL) {
        return;
    }
    oyama_panic_stop(panic);
    free(panic);
}

void oyama_panic_test_inject(oyama_panic *panic) {
    if (panic == NULL || panic->cb == NULL) {
        return;
    }
    panic->cb(panic->user_data);
}
