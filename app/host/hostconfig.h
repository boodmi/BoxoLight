#pragma once

#include <QString>
#include <QStringList>
#include <QList>
#include <QJsonObject>

// BoxoLight host mode: everything the UI process and the background agent
// have to agree on (paths, ports, where Sunshine lives, its credentials).
namespace HostConfig
{
    // Directory with the configuration of the Sunshine instance we manage
    QString hostDir();

    // Sunshine's base (HTTP) port. The web UI is +1, our clipboard channel is +22.
    int basePort();
    int webPort();
    int clipPort();
    int clipPortForHttpPort(int httpPort);

    // Path to the Sunshine executable or an empty string
    QString findSunshine();

    // Linux: the Sunshine package shipped inside ours (empty if there is none)
    QString bundledSunshinePackage();

    // Name of the local socket the agent listens on for commands
    QString controlName();

    // True if something accepts connections on the Sunshine port of this machine
    bool sunshineListening();

    // Creates sunshine.conf, apps.json and the web UI credentials for the
    // managed instance if they don't exist yet. Returns the config file path.
    QString ensureManagedConfig();

    // Login for the web API of the managed instance ("user"/"pass")
    QJsonObject managedCredentials();

    // Configuration directory of the Sunshine instance that is running on its
    // own (not started by us), as far as we can tell
    QString externalSunshineDir();

    // Certificate, key and state file of the running instance
    struct Identity {
        QString certPath;
        QString keyPath;
        QString statePath;
    };
    Identity identity(bool managed);

    // Sends a command to the agent and returns its reply (empty if not running)
    QByteArray agentCommand(const QByteArray& command, int timeoutMs = 400);

    // Starts the agent as a separate process that outlives the UI
    bool startAgent();

    // Run the agent when the user logs in
    bool autostartEnabled();
    void setAutostartEnabled(bool enabled);

    // Addresses of this computer somebody else can use to reach it
    struct LocalAddress {
        QString address;
        bool vpn;       // a tunnel (Tailscale, WireGuard, PPP...) rather than the local network
        bool wireless;
    };
    QList<LocalAddress> localAddresses();

    // Opens the main window: starts the UI or brings the running one forward
    void openMainWindow();

    // Requests to connect from an address the user has just turned away are
    // rejected without asking for a while (so nobody can pester with them)
    QString plainAddress(QString address);
    void muteAddress(const QString& address, int seconds);
    bool addressMuted(const QString& address);
}
