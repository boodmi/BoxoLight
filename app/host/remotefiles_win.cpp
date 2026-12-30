#include "remotefiles.h"

// BoxoLight: remote files as the "virtual files" of the Windows clipboard.
//
// The list of names (FileGroupDescriptorW) is given at once, and each file is
// a stream (FileContents) that Explorer reads on paste from a thread of its
// own, with its usual progress window and Cancel button. The plain file list
// (CF_HDROP) isn't offered on purpose: it needs the files to be on the disk,
// and plenty of programs ask for it right after something was copied.

#include <QDebug>
#include <QQueue>

#include <atomic>

#include <windows.h>
#include <objidl.h>
#include <ole2.h>
#include <shlobj.h>
#include <shldisp.h>

namespace {

struct Formats {
    CLIPFORMAT descriptor = (CLIPFORMAT)RegisterClipboardFormatW(L"FileGroupDescriptorW");
    CLIPFORMAT contents = (CLIPFORMAT)RegisterClipboardFormatW(L"FileContents");
    CLIPFORMAT effect = (CLIPFORMAT)RegisterClipboardFormatW(L"Preferred DropEffect");
    // By it we know our own files on the clipboard
    CLIPFORMAT mark = (CLIPFORMAT)RegisterClipboardFormatW(L"BoxoLight remote files");
    // Asks clipboard managers not to bother
    CLIPFORMAT noMonitor = (CLIPFORMAT)RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
};

const Formats& formats()
{
    static const Formats s_Formats;
    return s_Formats;
}

// What the streams share with the thread
struct Context {
    RemoteFilesPtr files;
    HANDLE dataEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::atomic<bool> quit { false };
    ~Context() { CloseHandle(dataEvent); }
};
typedef std::shared_ptr<Context> ContextPtr;

// Other programs' calls arrive as messages, so whoever waits here has to
// keep handling them
void dispatchMessages()
{
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

class ContentsStream : public IStream
{
public:
    ContentsStream(ContextPtr context, const RemoteOfferPtr& offer, int index, qint64 position = 0)
        : m_Context(context), m_Size(offer->items[index].size), m_Position(position)
    {
        m_Reader = m_Context->files->open(offer, index);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override
    {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (IsEqualIID(iid, __uuidof(IUnknown)) || IsEqualIID(iid, __uuidof(ISequentialStream)) ||
                IsEqualIID(iid, __uuidof(IStream))) {
            *object = static_cast<IStream*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_Refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG refs = --m_Refs;
        if (refs == 0) {
            delete this;
        }
        return refs;
    }

    HRESULT STDMETHODCALLTYPE Read(void* out, ULONG size, ULONG* readOut) override
    {
        if (out == nullptr) {
            return STG_E_INVALIDPOINTER;
        }

        // Another call may delete us while we wait
        AddRef();
        ULONG done = 0;
        HRESULT result = S_OK;
        while (done < size) {
            if (m_Context->quit) {
                result = STG_E_READFAULT;
                break;
            }
            int part = (int)qMin<ULONG>(size - done, 1024 * 1024);
            int count = m_Context->files->read(*m_Reader, m_Position, (char*)out + done, part);
            if (count == 0) {
                // The end
                result = S_FALSE;
                break;
            }
            if (count == RemoteFiles::Broken) {
                result = STG_E_READFAULT;
                break;
            }
            if (count == RemoteFiles::Wait) {
                // The event is shared, hence the short timeout
                HANDLE event = m_Context->dataEvent;
                MsgWaitForMultipleObjects(1, &event, FALSE, 50, QS_ALLINPUT);
                dispatchMessages();
                continue;
            }
            done += count;
            m_Position += count;
        }
        if (readOut != nullptr) {
            *readOut = done;
        }
        Release();
        return result;
    }

    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* newPosition) override
    {
        qint64 base = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? m_Position : m_Size;
        if (base + move.QuadPart < 0) {
            return STG_E_INVALIDFUNCTION;
        }
        m_Position = base + move.QuadPart;
        if (newPosition != nullptr) {
            newPosition->QuadPart = m_Position;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Stat(STATSTG* stat, DWORD) override
    {
        if (stat == nullptr) {
            return STG_E_INVALIDPOINTER;
        }
        ZeroMemory(stat, sizeof(*stat));
        stat->type = STGTY_STREAM;
        stat->cbSize.QuadPart = m_Size;
        stat->grfMode = STGM_READ;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CopyTo(IStream* stream, ULARGE_INTEGER size, ULARGE_INTEGER* readOut, ULARGE_INTEGER* writtenOut) override
    {
        if (stream == nullptr) {
            return STG_E_INVALIDPOINTER;
        }
        AddRef();
        QByteArray buffer(256 * 1024, Qt::Uninitialized);
        ULONGLONG done = 0;
        HRESULT result = S_OK;
        while (done < size.QuadPart) {
            ULONG count = 0;
            result = Read(buffer.data(), (ULONG)qMin<ULONGLONG>(buffer.size(), size.QuadPart - done), &count);
            if (FAILED(result) || count == 0) {
                break;
            }
            HRESULT written = stream->Write(buffer.constData(), count, nullptr);
            if (FAILED(written)) {
                result = written;
                break;
            }
            done += count;
        }
        if (readOut != nullptr) {
            readOut->QuadPart = done;
        }
        if (writtenOut != nullptr) {
            writtenOut->QuadPart = done;
        }
        Release();
        return FAILED(result) ? result : S_OK;
    }

    HRESULT STDMETHODCALLTYPE Clone(IStream** stream) override
    {
        if (stream == nullptr) {
            return STG_E_INVALIDPOINTER;
        }
        *stream = new ContentsStream(m_Context, m_Reader->offer, m_Reader->index, m_Position);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Revert() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }

private:
    virtual ~ContentsStream() { m_Context->files->close(m_Reader); }

    std::atomic<ULONG> m_Refs { 1 };
    ContextPtr m_Context;
    std::shared_ptr<RemoteReader> m_Reader;
    qint64 m_Size;
    qint64 m_Position;
};

// The capability tells Explorer that it may read from a thread of its own
class FilesData : public IDataObject, public IDataObjectAsyncCapability
{
public:
    FilesData(ContextPtr context, const RemoteOfferPtr& offer)
        : m_Context(context), m_Offer(offer)
    {
        for (int i = 0; i < offer->items.size(); i++) {
            // The structure has room for this much
            if (offer->items[i].name.size() < MAX_PATH) {
                m_Listed << i;
            }
            else {
                qWarning() << "Clipboard: the path is too long for Windows, left out:" << offer->items[i].name;
            }
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override
    {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (IsEqualIID(iid, __uuidof(IUnknown)) || IsEqualIID(iid, __uuidof(IDataObject))) {
            *object = static_cast<IDataObject*>(this);
        }
        else if (IsEqualIID(iid, __uuidof(IDataObjectAsyncCapability))) {
            *object = static_cast<IDataObjectAsyncCapability*>(this);
        }
        else {
            *object = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_Refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG refs = --m_Refs;
        if (refs == 0) {
            delete this;
        }
        return refs;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override
    {
        if (format == nullptr || medium == nullptr) {
            return E_INVALIDARG;
        }
        ZeroMemory(medium, sizeof(*medium));
        HRESULT known = QueryGetData(format);
        if (known != S_OK) {
            return known;
        }

        if (format->cfFormat == formats().contents) {
            int index = format->lindex < 0 && m_Listed.size() == 1 ? 0 : format->lindex;
            if (index < 0 || index >= m_Listed.size() || m_Offer->items[m_Listed[index]].dir) {
                return DV_E_LINDEX;
            }
            medium->tymed = TYMED_ISTREAM;
            medium->pstm = new ContentsStream(m_Context, m_Offer, m_Listed[index]);
            return S_OK;
        }

        QByteArray data;
        if (format->cfFormat == formats().descriptor) {
            data = descriptor();
        }
        else {
            DWORD value = format->cfFormat == formats().effect ? DROPEFFECT_COPY : 0;
            data = QByteArray((const char*)&value, sizeof(value));
        }
        HGLOBAL global = GlobalAlloc(GMEM_MOVEABLE, data.size());
        if (global == nullptr) {
            return E_OUTOFMEMORY;
        }
        memcpy(GlobalLock(global), data.constData(), data.size());
        GlobalUnlock(global);
        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = global;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override
    {
        if (format == nullptr) {
            return E_INVALIDARG;
        }
        if (!(format->dwAspect & DVASPECT_CONTENT)) {
            return DV_E_DVASPECT;
        }
        if (format->cfFormat == formats().contents) {
            return format->tymed & TYMED_ISTREAM ? S_OK : DV_E_TYMED;
        }
        if (format->cfFormat == formats().descriptor || format->cfFormat == formats().effect ||
                format->cfFormat == formats().mark || format->cfFormat == formats().noMonitor) {
            return format->tymed & TYMED_HGLOBAL ? S_OK : DV_E_TYMED;
        }
        return DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** result) override
    {
        if (direction != DATADIR_GET) {
            return E_NOTIMPL;
        }
        FORMATETC list[] = {
            { formats().descriptor, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL },
            { formats().contents, nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM },
            { formats().effect, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL },
            { formats().mark, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL },
            { formats().noMonitor, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL },
        };
        return SHCreateStdEnumFmtEtc(ARRAYSIZE(list), list, result);
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override
    {
        if (out != nullptr) {
            out->ptd = nullptr;
        }
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

    HRESULT STDMETHODCALLTYPE SetAsyncMode(WINBOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetAsyncMode(WINBOOL* async) override
    {
        if (async == nullptr) {
            return E_POINTER;
        }
        *async = VARIANT_TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE StartOperation(IBindCtx*) override
    {
        m_Operations++;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE InOperation(WINBOOL* active) override
    {
        if (active == nullptr) {
            return E_POINTER;
        }
        *active = m_Operations > 0 ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EndOperation(HRESULT, IBindCtx*, DWORD) override
    {
        m_Operations = qMax(0, m_Operations - 1);
        if (m_Operations == 0) {
            // Copied or cancelled: nothing more will be read
            m_Context->files->finished(m_Offer);
        }
        return S_OK;
    }

private:
    virtual ~FilesData() { m_Context->files->release(m_Offer); }

    QByteArray descriptor() const
    {
        QByteArray data(sizeof(FILEGROUPDESCRIPTORW) + m_Listed.size() * sizeof(FILEDESCRIPTORW), 0);
        FILEGROUPDESCRIPTORW* group = (FILEGROUPDESCRIPTORW*)data.data();
        group->cItems = (UINT)m_Listed.size();
        for (int i = 0; i < m_Listed.size(); i++) {
            const RemoteOffer::Item& item = m_Offer->items[m_Listed[i]];
            FILEDESCRIPTORW& file = group->fgd[i];
            file.dwFlags = FD_ATTRIBUTES | FD_PROGRESSUI | FD_UNICODE;
            file.dwFileAttributes = item.dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
            if (!item.dir) {
                file.dwFlags |= FD_FILESIZE;
                file.nFileSizeHigh = (DWORD)(item.size >> 32);
                file.nFileSizeLow = (DWORD)(item.size & 0xFFFFFFFF);
            }
            if (item.modified > 0) {
                // Hundreds of nanoseconds since 1601
                ULARGE_INTEGER time;
                time.QuadPart = (ULONGLONG)(item.modified + 11644473600LL) * 10000000ULL;
                file.dwFlags |= FD_WRITESTIME;
                file.ftLastWriteTime.dwLowDateTime = time.LowPart;
                file.ftLastWriteTime.dwHighDateTime = time.HighPart;
            }
            QString name = item.name;
            name.replace('/', '\\');
            memcpy(file.cFileName, name.utf16(), name.size() * sizeof(wchar_t));
        }
        return data;
    }

    std::atomic<ULONG> m_Refs { 1 };
    ContextPtr m_Context;
    RemoteOfferPtr m_Offer;
    QVector<int> m_Listed;
    int m_Operations = 0;
};

}

struct OleFiles::Private
{
    ContextPtr context = std::make_shared<Context>();
    HANDLE queueEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    QMutex mutex;
    bool pending = false;
    RemoteOfferPtr next;

    ~Private() { CloseHandle(queueEvent); }
};

OleFiles::OleFiles(RemoteFilesPtr files)
    : d(new Private)
{
    d->context->files = files;
    // Not the context itself: that would be a circle
    std::weak_ptr<Context> context = d->context;
    files->setWake([context]() {
        if (ContextPtr alive = context.lock()) {
            SetEvent(alive->dataEvent);
        }
    });
    setObjectName("BoxoLight files");
    start();
}

OleFiles::~OleFiles()
{
    d->context->quit = true;
    SetEvent(d->context->dataEvent);
    SetEvent(d->queueEvent);
    while (!wait(10)) {
        // The clipboard may be passing from this thread to that one, and then
        // Windows wants an answer from this one
        MSG message;
        PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
    }
    d->context->files->setWake(nullptr);
}

void OleFiles::publish(RemoteOfferPtr offer)
{
    QMutexLocker lock(&d->mutex);
    d->next = offer;
    d->pending = true;
    SetEvent(d->queueEvent);
}

void OleFiles::forgetPending()
{
    QMutexLocker lock(&d->mutex);
    d->next.reset();
    d->pending = false;
}

bool OleFiles::onClipboard()
{
    return IsClipboardFormatAvailable(formats().mark);
}

void OleFiles::run()
{
    if (FAILED(OleInitialize(nullptr))) {
        qWarning() << "Clipboard: no OLE, files can't be pasted";
        return;
    }

    FilesData* current = nullptr;
    auto takeOff = [&current]() {
        if (current != nullptr) {
            if (OleIsCurrentClipboard(current) == S_OK) {
                OleSetClipboard(nullptr);
            }
            current->Release();
            current = nullptr;
        }
    };

    while (!d->context->quit) {
        HANDLE event = d->queueEvent;
        MsgWaitForMultipleObjects(1, &event, FALSE, INFINITE, QS_ALLINPUT);
        dispatchMessages();

        bool pending;
        RemoteOfferPtr offer;
        {
            QMutexLocker lock(&d->mutex);
            pending = d->pending;
            offer = d->next;
            d->pending = false;
            d->next.reset();
        }
        if (!pending) {
            // Once something else was copied our object is of no use
            if (current != nullptr && OleIsCurrentClipboard(current) != S_OK) {
                current->Release();
                current = nullptr;
            }
            continue;
        }
        if (!offer) {
            takeOff();
            continue;
        }

        FilesData* data = new FilesData(d->context, offer);
        HRESULT result = E_FAIL;
        for (int attempt = 0; attempt < 20 && !d->context->quit; attempt++) {
            result = OleSetClipboard(data);
            if (result != CLIPBRD_E_CANT_OPEN) {
                break;
            }
            // Somebody else is looking at it right now
            HANDLE nothing = d->context->dataEvent;
            MsgWaitForMultipleObjects(1, &nothing, FALSE, 50, QS_ALLINPUT);
            dispatchMessages();
        }
        if (current != nullptr) {
            current->Release();
        }
        current = data;
        if (FAILED(result)) {
            qWarning() << "Clipboard: can't put the files on the clipboard:" << Qt::hex << (quint32)result;
        }
    }

    takeOff();
    OleUninitialize();
}
