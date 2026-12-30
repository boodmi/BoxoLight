#include "remotefiles.h"

// BoxoLight: remote files as a read-only file system (Linux).
//
// A Linux clipboard can carry files only as paths, so there has to be
// something at these paths the moment they are asked for. This is the least
// that does it: it talks to the kernel directly, and the mounting is done by
// fusermount3, which every desktop has for its own needs.

#include <QDebug>
#include <QDir>
#include <QHash>
#include <QStandardPaths>

#include <atomic>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_READ (128 * 1024)
#define BUFFER_SIZE (MAX_READ + 64 * 1024)
// The contents never change, so the kernel may remember all it was told
#define CACHE_SECONDS 3600
// An offer that left the clipboard stays this long after its last use
#define LINGER_MS 60000

struct FuseFiles::Private
{
    struct Node {
        quint64 parent = 0;
        quint64 key = 0;
        RemoteOfferPtr offer;   // none: a folder that nobody announced
        int index = -1;
        QHash<QByteArray, quint64> children;
        QVector<QByteArray> order;
    };
    struct PendingRead {
        quint64 unique;
        std::shared_ptr<RemoteReader> reader;
        qint64 offset;
        int size;
    };

    RemoteFilesPtr files;
    bool tried = false;
    QString mountPoint;
    int fd = -1;
    int wakeFd = -1;
    int commFd = -1;
    pid_t helper = -1;
    time_t started = 0;

    // Used by publish() and by the thread
    QMutex mutex;
    QHash<quint64, Node> nodes;
    quint64 lastNode = FUSE_ROOT_ID;
    QVector<RemoteOfferPtr> offers;

    // The thread's own
    QHash<quint64, std::shared_ptr<RemoteReader>> handles;
    quint64 lastHandle = 0;
    QVector<PendingRead> pending;
    QByteArray scratch;
    std::atomic<bool> quit { false };

    bool doMount(bool autoUnmount);
    static void runHelper(const QStringList& arguments);
    static void cleanStale(const QString& base);
    void reply(quint64 unique, int error, const void* data = nullptr, size_t size = 0);
    void fillAttr(quint64 id, const Node& node, struct fuse_attr& attr);
    void handle(const struct fuse_in_header* in, const char* body);
    void tryPending();
    void prune();
    void removeNode(quint64 id);
    quint64 addNode(quint64 parent, const QByteArray& name);
};

FuseFiles::FuseFiles(RemoteFilesPtr files)
    : d(new Private)
{
    d->files = files;
    d->started = time(nullptr);
    d->nodes[FUSE_ROOT_ID] = Private::Node();
}

FuseFiles::~FuseFiles()
{
    if (d->fd < 0) {
        return;
    }

    d->files->setWake(nullptr);
    d->quit = true;
    quint64 one = 1;
    (void)!write(d->wakeFd, &one, sizeof(one));
    wait();

    // Programs that still look at the files get errors from here on
    ::close(d->fd);
    Private::runHelper({ "-u", "-q", "-z", "--", d->mountPoint });
    if (d->commFd >= 0) {
        ::close(d->commFd);
    }
    if (d->helper > 0) {
        waitpid(d->helper, nullptr, 0);
    }
    ::close(d->wakeFd);
    QDir().rmdir(d->mountPoint);
}

static QString helperPath()
{
    QString path = QStandardPaths::findExecutable("fusermount3");
    if (path.isEmpty()) {
        path = QStandardPaths::findExecutable("fusermount");
    }
    return path;
}

// Starts the helper. "commFd" is where it sends the opened device to.
static pid_t startHelper(const QStringList& arguments, int commFd)
{
    // Everything is prepared here: between fork() and exec() in a program
    // with threads hardly anything is allowed
    QList<QByteArray> strings;
    strings << helperPath().toLocal8Bit();
    for (const QString& argument : arguments) {
        strings << argument.toLocal8Bit();
    }
    QVector<char*> argv;
    for (QByteArray& string : strings) {
        argv << string.data();
    }
    argv << nullptr;

    QByteArray comm = "_FUSE_COMMFD=" + QByteArray::number(commFd);
    QVector<char*> envp;
    for (char** variable = environ; *variable != nullptr; variable++) {
        if (strncmp(*variable, "_FUSE_COMMFD=", 13) != 0) {
            envp << *variable;
        }
    }
    if (commFd >= 0) {
        envp << comm.data();
    }
    envp << nullptr;

    pid_t pid = fork();
    if (pid == 0) {
        if (commFd >= 0) {
            fcntl(commFd, F_SETFD, 0);
        }
        execve(argv[0], argv.data(), envp.data());
        _exit(127);
    }
    return pid;
}

void FuseFiles::Private::runHelper(const QStringList& arguments)
{
    pid_t pid = startHelper(arguments, -1);
    if (pid > 0) {
        waitpid(pid, nullptr, 0);
    }
}

// What a process that crashed has left behind
void FuseFiles::Private::cleanStale(const QString& base)
{
    // Not QDir: it leaves out what can't be looked at, and a dead mount can't
    QStringList names;
    if (DIR* dir = opendir(QFile::encodeName(base).constData())) {
        while (struct dirent* entry = readdir(dir)) {
            if (strncmp(entry->d_name, "boxolight-files-", 16) == 0) {
                names << QString::fromLocal8Bit(entry->d_name);
            }
        }
        closedir(dir);
    }
    for (const QString& name : names) {
        int pid = name.section('-', 2, 2).toInt();
        if (pid > 0 && kill(pid, 0) != 0 && errno == ESRCH) {
            runHelper({ "-u", "-q", "-z", "--", base + "/" + name });
            QDir().rmdir(base + "/" + name);
        }
    }
}

bool FuseFiles::Private::doMount(bool autoUnmount)
{
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
        return false;
    }

    QString options = "ro,nosuid,nodev,fsname=BoxoLight,subtype=boxolight";
    if (autoUnmount) {
        // The helper stays and cleans up should we crash (where the system
        // lets it, otherwise see cleanStale())
        options += ",auto_unmount";
    }
    pid_t pid = startHelper({ "-o", options, "--", mountPoint }, sockets[0]);
    ::close(sockets[0]);
    if (pid < 0) {
        ::close(sockets[1]);
        return false;
    }

    // It answers with the opened device, or just goes away
    struct pollfd wait = { sockets[1], POLLIN, 0 };
    int received = -1;
    if (poll(&wait, 1, 5000) == 1) {
        char byte;
        char control[CMSG_SPACE(sizeof(int))];
        struct iovec iov = { &byte, 1 };
        struct msghdr message = {};
        message.msg_iov = &iov;
        message.msg_iovlen = 1;
        message.msg_control = control;
        message.msg_controllen = sizeof(control);
        if (recvmsg(sockets[1], &message, MSG_CMSG_CLOEXEC) > 0) {
            struct cmsghdr* head = CMSG_FIRSTHDR(&message);
            if (head != nullptr && head->cmsg_type == SCM_RIGHTS) {
                memcpy(&received, CMSG_DATA(head), sizeof(int));
            }
        }
    }

    if (received < 0) {
        ::close(sockets[1]);
        kill(pid, SIGTERM);
        waitpid(pid, nullptr, 0);
        return false;
    }

    if (autoUnmount) {
        commFd = sockets[1];
        helper = pid;
    }
    else {
        ::close(sockets[1]);
        waitpid(pid, nullptr, 0);
    }
    fd = received;
    return true;
}

bool FuseFiles::mount()
{
    if (d->tried) {
        return d->fd >= 0;
    }
    d->tried = true;

    if (helperPath().isEmpty() || access("/dev/fuse", R_OK | W_OK) != 0) {
        qWarning() << "Clipboard: no FUSE here, pasted files will be downloaded in one go";
        return false;
    }

    QString base = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (base.isEmpty()) {
        return false;
    }
    Private::cleanStale(base);
    static int s_Count = 0;
    d->mountPoint = base + "/boxolight-files-" + QString::number(getpid()) + "-" + QString::number(++s_Count);
    if (!QDir().mkpath(d->mountPoint)) {
        return false;
    }

    if (!d->doMount(true) && !d->doMount(false)) {
        qWarning() << "Clipboard: can't mount" << d->mountPoint << "- pasted files will be downloaded in one go";
        QDir().rmdir(d->mountPoint);
        return false;
    }

    fcntl(d->fd, F_SETFL, fcntl(d->fd, F_GETFL) | O_NONBLOCK);
    d->wakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    int wakeFd = d->wakeFd;
    d->files->setWake([wakeFd]() {
        quint64 one = 1;
        (void)!write(wakeFd, &one, sizeof(one));
    });
    setObjectName("BoxoLight files");
    start();
    qInfo() << "Clipboard: remote files are shown in" << d->mountPoint;
    return true;
}

quint64 FuseFiles::Private::addNode(quint64 parent, const QByteArray& name)
{
    quint64 id = ++lastNode;
    Node node;
    node.parent = parent;
    node.key = nodes[parent].key;
    nodes[id] = node;
    nodes[parent].children[name] = id;
    nodes[parent].order << name;
    return id;
}

void FuseFiles::Private::removeNode(quint64 id)
{
    const QList<quint64> children = nodes.value(id).children.values();
    for (quint64 child : children) {
        removeNode(child);
    }
    nodes.remove(id);
}

QStringList FuseFiles::publish(const RemoteOfferPtr& offer)
{
    QMutexLocker lock(&d->mutex);

    QByteArray rootName = QByteArray::number(offer->key);
    quint64 root = d->addNode(FUSE_ROOT_ID, rootName);
    d->nodes[root].key = offer->key;

    for (int i = 0; i < offer->items.size(); i++) {
        quint64 id = root;
        const QStringList parts = offer->items[i].name.split('/');
        for (const QString& part : parts) {
            QByteArray name = QFile::encodeName(part);
            quint64 next = d->nodes[id].children.value(name);
            id = next != 0 ? next : d->addNode(id, name);
        }
        d->nodes[id].offer = offer;
        d->nodes[id].index = i;
    }
    d->offers << offer;

    QStringList paths;
    for (const QString& name : std::as_const(offer->top)) {
        paths << d->mountPoint + "/" + QString::fromLatin1(rootName) + "/" + name;
    }
    return paths;
}

void FuseFiles::Private::reply(quint64 unique, int error, const void* data, size_t size)
{
    struct fuse_out_header out;
    out.unique = unique;
    out.error = -error;
    out.len = sizeof(out) + (error == 0 ? size : 0);

    struct iovec iov[2] = { { &out, sizeof(out) }, { (void*)data, size } };
    // ENOENT: the one who asked was interrupted meanwhile
    (void)!writev(fd, iov, error == 0 && size > 0 ? 2 : 1);
}

void FuseFiles::Private::fillAttr(quint64 id, const Node& node, struct fuse_attr& attr)
{
    memset(&attr, 0, sizeof(attr));
    bool file = node.offer && !node.offer->items[node.index].dir;
    qint64 modified = node.offer ? node.offer->items[node.index].modified : 0;

    attr.ino = id;
    attr.size = file ? node.offer->items[node.index].size : 0;
    attr.blocks = (attr.size + 511) / 512;
    attr.atime = attr.mtime = attr.ctime = modified > 0 ? modified : started;
    attr.mode = file ? (S_IFREG | 0600) : (S_IFDIR | 0700);
    attr.nlink = file ? 1 : 2;
    attr.uid = getuid();
    attr.gid = getgid();
    attr.blksize = 4096;
}

void FuseFiles::Private::handle(const struct fuse_in_header* in, const char* body)
{
    switch (in->opcode) {
    case FUSE_INIT: {
        const struct fuse_init_in* init = (const struct fuse_init_in*)body;
        struct fuse_init_out out;
        memset(&out, 0, sizeof(out));
        out.major = FUSE_KERNEL_VERSION;
        if (init->major > FUSE_KERNEL_VERSION) {
            // It asks again in our version
            reply(in->unique, 0, &out, sizeof(out));
            break;
        }
        out.minor = qMin<quint32>(init->minor, FUSE_KERNEL_MINOR_VERSION);
        out.max_readahead = qMin<quint32>(init->max_readahead, MAX_READ);
        out.flags = init->flags & FUSE_ASYNC_READ;
        out.max_background = 16;
        out.congestion_threshold = 12;
        out.max_write = 4096;
        out.time_gran = 1;
        reply(in->unique, 0, &out, out.minor < 23 ? FUSE_COMPAT_22_INIT_OUT_SIZE : sizeof(out));
        break;
    }

    case FUSE_LOOKUP: {
        QMutexLocker lock(&mutex);
        auto it = nodes.constFind(in->nodeid);
        quint64 id = it == nodes.constEnd() ? 0 : it->children.value(QByteArray(body));
        if (id == 0) {
            reply(in->unique, ENOENT);
            break;
        }
        struct fuse_entry_out out;
        memset(&out, 0, sizeof(out));
        out.nodeid = id;
        out.generation = 1;
        out.entry_valid = CACHE_SECONDS;
        out.attr_valid = CACHE_SECONDS;
        fillAttr(id, nodes[id], out.attr);
        reply(in->unique, 0, &out, sizeof(out));
        break;
    }

    case FUSE_GETATTR: {
        QMutexLocker lock(&mutex);
        if (!nodes.contains(in->nodeid)) {
            reply(in->unique, ESTALE);
            break;
        }
        struct fuse_attr_out out;
        memset(&out, 0, sizeof(out));
        out.attr_valid = CACHE_SECONDS;
        fillAttr(in->nodeid, nodes[in->nodeid], out.attr);
        reply(in->unique, 0, &out, sizeof(out));
        break;
    }

    case FUSE_OPEN: {
        const struct fuse_open_in* open = (const struct fuse_open_in*)body;
        QMutexLocker lock(&mutex);
        Node node = nodes.value(in->nodeid);
        lock.unlock();
        if (!node.offer || node.offer->items[node.index].dir) {
            reply(in->unique, node.offer ? EISDIR : ESTALE);
            break;
        }
        if ((open->flags & O_ACCMODE) != O_RDONLY) {
            reply(in->unique, EROFS);
            break;
        }
        struct fuse_open_out out;
        memset(&out, 0, sizeof(out));
        out.fh = ++lastHandle;
        out.open_flags = FOPEN_KEEP_CACHE;
        handles[out.fh] = files->open(node.offer, node.index);
        reply(in->unique, 0, &out, sizeof(out));
        break;
    }

    case FUSE_READ: {
        const struct fuse_read_in* read = (const struct fuse_read_in*)body;
        std::shared_ptr<RemoteReader> reader = handles.value(read->fh);
        if (!reader) {
            reply(in->unique, EBADF);
            break;
        }
        pending << PendingRead{ in->unique, reader, (qint64)read->offset, (int)qMin<quint32>(read->size, MAX_READ) };
        break;
    }

    case FUSE_RELEASE: {
        const struct fuse_release_in* release = (const struct fuse_release_in*)body;
        std::shared_ptr<RemoteReader> reader = handles.take(release->fh);
        if (reader) {
            files->close(reader);
        }
        reply(in->unique, 0);
        break;
    }

    case FUSE_OPENDIR: {
        struct fuse_open_out out;
        memset(&out, 0, sizeof(out));
        reply(in->unique, 0, &out, sizeof(out));
        break;
    }

    case FUSE_READDIR: {
        const struct fuse_read_in* read = (const struct fuse_read_in*)body;
        QMutexLocker lock(&mutex);
        Node node = nodes.value(in->nodeid);
        QByteArray list;
        for (qsizetype i = (qsizetype)read->offset; i < node.order.size() + 2; i++) {
            QByteArray name = i == 0 ? QByteArray(".") : i == 1 ? QByteArray("..") : node.order[i - 2];
            quint64 id = i == 0 ? in->nodeid : i == 1 ? qMax<quint64>(node.parent, FUSE_ROOT_ID) : node.children.value(name);
            const Node child = nodes.value(id);
            bool file = child.offer && !child.offer->items[child.index].dir;

            size_t size = FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + name.size());
            if (list.size() + size > read->size) {
                break;
            }
            QByteArray entry(size, 0);
            struct fuse_dirent* dirent = (struct fuse_dirent*)entry.data();
            dirent->ino = id;
            dirent->off = i + 1;
            dirent->namelen = name.size();
            dirent->type = file ? (S_IFREG >> 12) : (S_IFDIR >> 12);
            memcpy(entry.data() + FUSE_NAME_OFFSET, name.constData(), name.size());
            list += entry;
        }
        reply(in->unique, 0, list.constData(), list.size());
        break;
    }

    case FUSE_RELEASEDIR:
        reply(in->unique, 0);
        break;

    case FUSE_STATFS: {
        struct fuse_statfs_out out;
        memset(&out, 0, sizeof(out));
        out.st.bsize = out.st.frsize = 4096;
        out.st.namelen = 255;
        reply(in->unique, 0, &out, sizeof(out));
        break;
    }

    case FUSE_INTERRUPT: {
        const struct fuse_interrupt_in* interrupt = (const struct fuse_interrupt_in*)body;
        for (int i = 0; i < pending.size(); i++) {
            if (pending[i].unique == interrupt->unique) {
                reply(pending[i].unique, EINTR);
                pending.removeAt(i);
                break;
            }
        }
        break;
    }

    case FUSE_FORGET:
    case FUSE_BATCH_FORGET:
        // Node numbers are never used twice, nothing to do. No answer either.
        break;

    case FUSE_DESTROY:
        reply(in->unique, 0);
        break;

    default:
        reply(in->unique, ENOSYS);
    }
}

void FuseFiles::Private::tryPending()
{
    for (int i = 0; i < pending.size(); ) {
        PendingRead& read = pending[i];

        // The kernel takes a short answer for the end of the file, so an
        // answer has to be complete
        int done = 0;
        int count;
        do {
            count = files->read(*read.reader, read.offset + done, scratch.data() + done, read.size - done);
            done += qMax(0, count);
        } while (count > 0 && done < read.size);

        if (count == RemoteFiles::Wait) {
            i++;
            continue;
        }
        if (count == RemoteFiles::Broken) {
            reply(read.unique, EIO);
        }
        else {
            reply(read.unique, 0, scratch.constData(), done);
        }
        pending.removeAt(i);
    }
}

// Forgets the offers that nobody needs anymore. Their downloads go with them.
void FuseFiles::Private::prune()
{
    QVector<RemoteOfferPtr> old;
    {
        QMutexLocker lock(&mutex);
        for (int i = 0; i < offers.size(); ) {
            bool unused;
            {
                QMutexLocker filesLock(&files->mutex);
                const RemoteOffer& offer = *offers[i];
                unused = offer.released && offer.readers == 0 && RemoteFiles::now() - offer.lastUse > LINGER_MS;
            }
            if (!unused) {
                i++;
                continue;
            }
            QByteArray name = QByteArray::number(offers[i]->key);
            quint64 id = nodes[FUSE_ROOT_ID].children.take(name);
            nodes[FUSE_ROOT_ID].order.removeAll(name);
            removeNode(id);
            old << offers.takeAt(i);
        }
    }
}

void FuseFiles::run()
{
    QByteArray buffer(BUFFER_SIZE, 0);
    d->scratch.resize(MAX_READ);
    qint64 lastPrune = RemoteFiles::now();

    while (!d->quit) {
        struct pollfd wait[2] = { { d->fd, POLLIN, 0 }, { d->wakeFd, POLLIN, 0 } };
        poll(wait, 2, 10000);

        if (wait[1].revents & POLLIN) {
            quint64 count;
            (void)!::read(d->wakeFd, &count, sizeof(count));
        }
        if (wait[0].revents & POLLIN) {
            ssize_t size = ::read(d->fd, buffer.data(), buffer.size());
            if (size < 0 && errno == ENODEV) {
                // Unmounted from outside
                break;
            }
            if (size >= (ssize_t)sizeof(struct fuse_in_header)) {
                // Room for the terminating zero of names is there
                if (size < buffer.size()) {
                    buffer.data()[size] = 0;
                }
                d->handle((const struct fuse_in_header*)buffer.constData(),
                          buffer.constData() + sizeof(struct fuse_in_header));
            }
        }
        else if (wait[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            break;
        }

        d->tryPending();
        if (RemoteFiles::now() - lastPrune > 10000) {
            lastPrune = RemoteFiles::now();
            d->prune();
        }
    }

    for (const Private::PendingRead& read : std::as_const(d->pending)) {
        d->reply(read.unique, EIO);
    }
    d->pending.clear();
    for (const auto& reader : std::as_const(d->handles)) {
        d->files->close(reader);
    }
    d->handles.clear();
}
