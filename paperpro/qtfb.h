/*
 * qtfb.h: a minimal client for AppLoad's "qtfb" shared framebuffer
 * (https://github.com/asivery/rm-appload, src/qtfb/common.h). AppLoad
 * starts an external app with QTFB_KEY set; the app connects to the
 * unix socket below, asks for a framebuffer by that key, maps the
 * shared memory it is given, draws into it and sends update requests.
 * Input arrives on the same socket.
 *
 * The message layouts below must match AppLoad's byte for byte.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace qtfb {

enum {
    MSG_INITIALIZE = 0, MSG_UPDATE = 1, MSG_CUSTOM_INITIALIZE = 2,
    MSG_TERMINATE = 3, MSG_USERINPUT = 4, MSG_SET_REFRESH_MODE = 5,
    MSG_REQUEST_FULL_REFRESH = 6, MSG_DEVICE_STATE_CHANGED = 7,
    MSG_DEVICE_STATE_INIT = 8,
};
enum { FMT_RMPP_RGB888 = 1 };
enum { UPDATE_ALL = 0, UPDATE_PARTIAL = 1 };
enum {
    TOUCH_PRESS = 0x10, TOUCH_RELEASE = 0x11, TOUCH_UPDATE = 0x12,
    PEN_PRESS = 0x20, PEN_RELEASE = 0x21, PEN_UPDATE = 0x22,
    BTN_PRESS = 0x30, BTN_RELEASE = 0x31,
};
enum { REFRESH_UFAST = 0, REFRESH_FAST = 1, REFRESH_ANIMATE = 2,
       REFRESH_CONTENT = 3, REFRESH_UI = 4 };

struct InitMsg { int key; uint8_t type; };
struct UpdateMsg { int type; int x, y, w, h; };
struct ClientMessage {
    uint8_t type;
    union {
        InitMsg init;
        UpdateMsg update;
        struct { int key; uint8_t type; uint16_t w, h; } customInit;
        int refreshMode;
    };
};
struct InitReply { int shmKey; size_t shmSize; };
struct UserInput { int inputType; int devId; int x, y, d; };
struct ServerMessage {
    uint8_t type;
    union {
        InitReply init;
        UserInput input;
        struct { int reason; int value; } state;
    };
};

class Connection {
  public:
    /* Returns false (with a message on stderr) if anything fails. */
    bool open(int key, int width, int height);
    unsigned char *shm = nullptr;
    size_t shmSize = 0;
    int fd = -1;               /* poll() this for input */
    /* 1 = got a message, 0 = nothing waiting, -1 = server gone. */
    int poll(ServerMessage &msg);
    void updateAll();
    void updatePartial(int x, int y, int w, int h);
    void fullRefresh();
    void setRefreshMode(int mode);
    /* Say goodbye (MSG_TERMINATE), unmap and close the socket. */
    void close();
  private:
    void send(const ClientMessage &m);
};

}
