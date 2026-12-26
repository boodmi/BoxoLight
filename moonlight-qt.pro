TEMPLATE = subdirs
SUBDIRS = \
    moonlight-common-c \
    qmdnsengine \
    app \
    mini-sps-patcher

# Build the dependencies in parallel before the final app
app.depends = qmdnsengine moonlight-common-c mini-sps-patcher
# AntiHooking needs the MSVC-built Detours library, so MinGW builds go without it
win32:!winrt:!*-g++ {
    SUBDIRS += AntiHooking
    app.depends += AntiHooking
}

# Support debug and release builds from command line for CI
CONFIG += debug_and_release

# Run our compile tests
load(configure)
qtCompileTest(SL)
qtCompileTest(EGL)
