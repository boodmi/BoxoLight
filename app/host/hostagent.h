#pragma once

// BoxoLight host agent: the background process that makes this computer
// reachable. It keeps Sunshine running (unless one is already running on its
// own) and serves the clipboard channel. Started with "--host-agent".
namespace HostAgent
{
    bool requested(int argc, char* argv[]);
    int run(int argc, char* argv[]);
}
