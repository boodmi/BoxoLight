#pragma once

#include <QImage>
#include <QSize>
#include <QString>

// BoxoLight: the privacy mode of a computer that is being controlled.
//
// The one who is connected may ask to hide what they do from whoever sits at
// the computer. A window covers every screen with a notice, and the keyboard
// and the mouse of the computer itself are ignored; the picture that goes to
// the one who is connected shows the desktop as it is.
//
// It runs as a process of its own (--host-curtain), started and stopped by the
// background process: whatever happens to it, the keyboard and the mouse come
// back the moment it is gone. The person at the computer ends it by holding
// Esc for five seconds.
//
// Windows only (10 version 2004 and newer): it needs windows that are left
// out of screen capture, and a way to tell real key presses from sent ones.
namespace Curtain
{
    bool supported();

    // What the covered screen shows
    QImage picture(QSize pixels, const QString& who);

    // The process. Exit code 3: could not hide the windows from the capture.
    int run(int argc, char* argv[]);
}
