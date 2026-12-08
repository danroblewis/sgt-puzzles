#include "qtfb.h"
#include <sys/socket.h>
#include <sys/mman.h>
#include <sys/un.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>

using namespace qtfb;

static_assert(sizeof(ClientMessage) == 24, "qtfb ClientMessage layout");
static_assert(offsetof(ServerMessage, input) == 8, "qtfb ServerMessage layout");

bool Connection::open(int key, int width, int height)
{
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (s < 0) { perror("qtfb: socket"); return false; }
    sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, "/tmp/qtfb.sock", sizeof(addr.sun_path) - 1);
    if (connect(s, (sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("qtfb: connect /tmp/qtfb.sock");
        ::close(s);
        return false;
    }
    ClientMessage m = {};
    m.type = MSG_CUSTOM_INITIALIZE;
    m.customInit.key = key;
    m.customInit.type = FMT_RMPP_RGB888;
    m.customInit.w = width;
    m.customInit.h = height;
    if (::send(s, &m, sizeof(m), 0) < 0) { perror("qtfb: init"); return false; }
    ServerMessage r = {};
    if (recv(s, &r, sizeof(r), 0) < 1) { perror("qtfb: init reply"); return false; }
    char name[32];
    snprintf(name, sizeof(name), "/qtfb_%d", r.init.shmKey);
    int sfd = shm_open(name, O_RDWR, 0);
    if (sfd < 0) { perror("qtfb: shm_open"); return false; }
    void *p = mmap(NULL, r.init.shmSize, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
    ::close(sfd);
    if (p == MAP_FAILED) { perror("qtfb: mmap"); return false; }
    shm = (unsigned char *)p;
    shmSize = r.init.shmSize;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    fd = s;
    return true;
}

int Connection::poll(ServerMessage &msg)
{
    ssize_t n = recv(fd, &msg, sizeof(msg), 0);
    if (n > 0) return 1;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
        return 0;
    return -1;
}

void Connection::send(const ClientMessage &m)
{
    ::send(fd, &m, sizeof(m), MSG_NOSIGNAL);
}

void Connection::updateAll()
{
    ClientMessage m = {};
    m.type = MSG_UPDATE;
    m.update.type = UPDATE_ALL;
    send(m);
}

void Connection::updatePartial(int x, int y, int w, int h)
{
    ClientMessage m = {};
    m.type = MSG_UPDATE;
    m.update = { UPDATE_PARTIAL, x, y, w, h };
    send(m);
}

void Connection::fullRefresh()
{
    ClientMessage m = {};
    m.type = MSG_REQUEST_FULL_REFRESH;
    send(m);
}

void Connection::setRefreshMode(int mode)
{
    ClientMessage m = {};
    m.type = MSG_SET_REFRESH_MODE;
    m.refreshMode = mode;
    send(m);
}

void Connection::close()
{
    if (fd < 0) return;
    ClientMessage m = {};
    m.type = MSG_TERMINATE;
    send(m);
    if (shm) munmap(shm, shmSize);
    shm = nullptr;
    ::close(fd);
    fd = -1;
}
