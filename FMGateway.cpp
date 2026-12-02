/*
*   Copyright (C) 2016,2017,2018,2020,2021,2024,2025 by Jonathan Naylor G4KLX
*   Copyright (C) 2026 ZUM Radio, Inc.
*
*   This program is free software; you can redistribute it and/or modify
*   it under the terms of the GNU General Public License as published by
*   the Free Software Foundation; either version 2 of the License, or
*   (at your option) any later version.
*
*   This program is distributed in the hope that it will be useful,
*   but WITHOUT ANY WARRANTY; without even the implied warranty of
*   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
*   GNU General Public License for more details.
*
*   You should have received a copy of the GNU General Public License
*   along with this program; if not, write to the Free Software
*   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
*/

#include "MQTTConnection.h"
#include "USRPNetwork.h"
#include "RAWNetwork.h"
#include "IAXNetwork.h"
#include "ASLControl.h"
#if defined(HAS_VAFM)
#include "VAFMNetwork.h"
#endif
#include "FMNetwork.h"
#include "UDPSocket.h"
#include "FMGateway.h"
#include "StopWatch.h"
#include "Network.h"
#include "Version.h"
#include "Thread.h"
#include "Timer.h"
#include "Utils.h"
#include "Conf.h"
#include "Log.h"
#include "GitVersion.h"

#if defined(_WIN32) || defined(_WIN64)
#include <Windows.h>
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <pwd.h>
#endif

#if defined(_WIN32) || defined(_WIN64)
const char* DEFAULT_INI_FILE = "FMGateway.ini";
#else
const char* DEFAULT_INI_FILE = "/etc/FMGateway.ini";
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <ctime>
#include <cstring>
#include <chrono>
#include <deque>
#include <mutex>

// In Log.cpp
extern CMQTTConnection* m_mqtt;

const unsigned int BUFFER_LENGTH = 500U;

static bool m_killed = false;
static int  m_signal = 0;

// Mosquitto callbacks run on a separate thread. Defer all ASL operations
// to the gateway loop; never manipulate CIAXNetwork from this callback.
static std::mutex g_commandMutex;
static std::deque<std::string> g_commands;
static void onASLCommand(const unsigned char* data, unsigned int length)
{
	if (data == nullptr || length == 0U || length > 128U) return;
	const std::string command(reinterpret_cast<const char*>(data), length);
	if (command.find('\0') != std::string::npos) return;
	std::lock_guard<std::mutex> lock(g_commandMutex);
	if (g_commands.size() < 16U) g_commands.push_back(command);
}

// MQTT activity is derived from gateway transport state, not the modem's
// physical PTT output. Keep the implementation here to avoid adding source
// modules or changing the user's Visual Studio project files.
class CActivityPublisher {
public:
	CActivityPublisher() : m_initialised(false), m_online(true), m_node(), m_talker(), m_monitor(false),
		m_activity{false, false, false, false}, m_started(), m_startNode(), m_startSource() {}

	void update(bool rfRx, bool rfTx, bool networkRx, bool networkTx,
	            const CIAXNetwork& iax, bool promptAudio, bool online = true)
	{
		const bool next[4U] = {rfRx, rfTx, networkRx, networkTx};
		static const char* NAMES[4U] = {"rf_rx", "rf_tx", "network_rx", "network_tx"};
		const auto now = std::chrono::steady_clock::now();
		const std::string connectedNode = iax.isConnected() ? iax.getDestinationId() : std::string();
		const std::string talker;
		const bool monitor = iax.isConnected() && iax.isMonitor();
		bool changed = !m_initialised || connectedNode != m_node || talker != m_talker ||
			monitor != m_monitor || online != m_online;
		for (unsigned int i = 0U; i < 4U; i++) {
			if (m_activity[i] == next[i]) continue;
			changed = true;
			nlohmann::json event;
			event["event"] = std::string(NAMES[i]) + (next[i] ? "_start" : "_end");
			event["active"] = next[i];
			if (next[i]) {
				m_started[i] = now;
				m_startNode[i] = connectedNode;
				m_startSource[i] = i == 0U || i == 3U ? "rf" :
					(i == 2U ? "iax" : (promptAudio ? "local_prompt" : "iax"));
			} else {
				event["duration_ms"] = static_cast<unsigned int>(
					std::chrono::duration_cast<std::chrono::milliseconds>(now - m_started[i]).count());
			}
			const std::string& eventNode = next[i] ? connectedNode : m_startNode[i];
			if (eventNode.empty()) event["connected_node"] = nullptr;
			else event["connected_node"] = eventNode;
			const std::string& eventTalker = next[i] ? talker : m_talker;
			if (eventTalker.empty()) event["talker_node"] = nullptr;
			else event["talker_node"] = eventTalker;
			event["source"] = m_startSource[i];
			WriteActivityEvent(event);
			m_activity[i] = next[i];
		}
		if (!changed) return;
		m_initialised = true;
		m_online = online;
		m_node = connectedNode;
		m_talker = talker;
		m_monitor = monitor;
		nlohmann::json status;
		status["online"] = online;
		status["rf_rx"] = next[0U];
		status["rf_tx"] = next[1U];
		status["network_rx"] = next[2U];
		status["network_tx"] = next[3U];
		if (connectedNode.empty()) status["connected_node"] = nullptr;
		else status["connected_node"] = connectedNode;
		status["selected_node"] = iax.getDestinationId();
		status["connection_mode"] = connectedNode.empty() ? "none" : (monitor ? "monitor" : "transceive");
		if (talker.empty()) status["talker_node"] = nullptr;
		else status["talker_node"] = talker;
		WriteActivityStatus(status);
	}

private:
	bool m_initialised;
	bool m_online;
	std::string m_node;
	std::string m_talker;
	bool m_monitor;
	bool m_activity[4U];
	std::chrono::steady_clock::time_point m_started[4U];
	std::string m_startNode[4U];
	std::string m_startSource[4U];
};

#if !defined(_WIN32) && !defined(_WIN64)
static void sigHandler(int signum)
{
	m_killed = true;
	m_signal = signum;
}
#endif

int main(int argc, char** argv)
{
	const char* iniFile = DEFAULT_INI_FILE;
	if (argc > 1) {
		for (int currentArg = 1; currentArg < argc; ++currentArg) {
			std::string arg = argv[currentArg];
			if ((arg == "-v") || (arg == "--version")) {
				::fprintf(stdout, "FMGateway version %s git #%.7s\n", VERSION, gitversion);
				return 0;
			} else if (arg.substr(0, 1) == "-") {
				::fprintf(stderr, "Usage: FMGateway [-v|--version] [filename]\n");
				return 1;
			} else {
				iniFile = argv[currentArg];
			}
		}
	}

#if !defined(_WIN32) && !defined(_WIN64)
	::signal(SIGINT,  sigHandler);
	::signal(SIGTERM, sigHandler);
	::signal(SIGHUP,  sigHandler);
#endif

	int ret = 0;

	do {
		m_signal = 0;
		m_killed = false;

		CFMGateway* gateway = new CFMGateway(std::string(iniFile));
		ret = gateway->run();

		delete gateway;

		switch (m_signal) {
			case 0:
				break;
			case 2:
				::LogInfo("FMGateway-%s exited on receipt of SIGINT", VERSION);
				break;
			case 15:
				::LogInfo("FMGateway-%s exited on receipt of SIGTERM", VERSION);
				break;
			case 1:
				::LogInfo("FMGateway-%s is restarting on receipt of SIGHUP", VERSION);
				break;
			default:
				::LogInfo("FMGateway-%s exited on receipt of an unknown signal", VERSION);
				break;
		}
	} while (m_signal == 1);

	::LogFinalise();

	return ret;
}

CFMGateway::CFMGateway(const std::string& file) :
m_file(file)
{
	CUDPSocket::startup();
}

CFMGateway::~CFMGateway()
{
	CUDPSocket::shutdown();
}

int CFMGateway::run()
{
	CConf conf(m_file);
	bool ret = conf.read();
	if (!ret) {
		::fprintf(stderr, "FMGateway: cannot read the .ini file\n");
		return 1;
	}

#if !defined(_WIN32) && !defined(_WIN64)
	bool m_daemon = conf.getDaemon();
	if (m_daemon) {
		// Create new process
		pid_t pid = ::fork();
		if (pid == -1) {
			::fprintf(stderr, "Couldn't fork() , exiting\n");
			return 1;
		} else if (pid != 0) {
			exit(EXIT_SUCCESS);
		}

		// Create new session and process group
		if (::setsid() == -1) {
			::fprintf(stderr, "Couldn't setsid(), exiting\n");
			return 1;
		}

		// Set the working directory to the root directory
		if (::chdir("/") == -1) {
			::fprintf(stderr, "Couldn't cd /, exiting\n");
			return 1;
		}

		// If we are currently root...
		if (getuid() == 0) {
			struct passwd* user = ::getpwnam("mmdvm");
			if (user == nullptr) {
				::fprintf(stderr, "Could not get the mmdvm user, exiting\n");
				return 1;
			}

			uid_t mmdvm_uid = user->pw_uid;
			gid_t mmdvm_gid = user->pw_gid;

			// Set user and group ID's to mmdvm:mmdvm
			if (setgid(mmdvm_gid) != 0) {
				::fprintf(stderr, "Could not set mmdvm GID, exiting\n");
				return 1;
			}

			if (setuid(mmdvm_uid) != 0) {
				::fprintf(stderr, "Could not set mmdvm UID, exiting\n");
				return 1;
			}

			// Double check it worked (AKA Paranoia)
			if (setuid(0) != -1) {
				::fprintf(stderr, "It's possible to regain root - something is wrong!, exiting\n");
				return 1;
			}
		}
	}
#endif

	::LogInitialise(conf.getLogDisplayLevel(), conf.getLogMQTTLevel());

	std::vector<std::pair<std::string, void (*)(const unsigned char*, unsigned int)>> subscriptions;
	if (conf.getProtocol() == "IAX" && conf.getMQTTControlEnabled())
		subscriptions.push_back(std::make_pair("command", onASLCommand));

	m_mqtt = new CMQTTConnection(conf.getMQTTAddress(), conf.getMQTTPort(), conf.getMQTTName(), conf.getMQTTAuthEnabled(), conf.getMQTTUsername(), conf.getMQTTPassword(), subscriptions, conf.getMQTTKeepalive());
	ret = m_mqtt->open();
	if (!ret) {
		LogWarning("MQTT is unavailable; FMGateway will continue without MQTT monitoring");
		delete m_mqtt;
		m_mqtt = nullptr;
	}

#if !defined(_WIN32) && !defined(_WIN64)
	if (m_daemon) {
		::close(STDIN_FILENO);
		::close(STDOUT_FILENO);
		::close(STDERR_FILENO);
	}
#endif

	CFMNetwork localNetwork(conf.getNetworkLocalAddress(), conf.getNetworkLocalPort(), conf.getNetworkRptAddress(), conf.getNetworkRptPort(), conf.getNetworkDebug());
	ret = localNetwork.open();
	if (!ret)
		return 1;

	INetwork* network = nullptr;
	if (conf.getProtocol() == "USRP") {
		network = new CUSRPNetwork(conf.getUSRPLocalAddress(), conf.getUSRPLocalPort(), conf.getUSRPRemoteAddress(), conf.getUSRPRemotePort(), conf.getUSRPDebug());
	} else if (conf.getProtocol() == "RAW") {
		network = new CRAWNetwork(conf.getRAWLocalAddress(), conf.getRAWLocalPort(), conf.getRAWRemoteAddress(), conf.getRAWRemotePort(), conf.getRAWSampleRate(), conf.getRAWSquelchFile(), conf.getRAWDebug());
	} else if (conf.getProtocol() == "IAX") {
		network = new CIAXNetwork(conf.getIAXHostsFile1(), conf.getIAXHostsFile2(), conf.getIAXAuthAddress(), conf.getIAXAuthPort(), conf.getIAXLocalPort(), conf.getIAXPassword(), conf.getIAXSourceId(), conf.getIAXDestinationId(), conf.getIAXAutoConnect(), conf.getIAXDebug());
	}
#if defined(HAS_VAFM)
	else if (conf.getProtocol() == "VAFM") {
		network = new CVAFMNetwork(conf.getCallsign(), conf.getVAFMPassphrase(), conf.getVAFMLocalAddress(), conf.getVAFMLocalPort(), conf.getVAFMRemoteAddress(), conf.getVAFMRemotePort(), conf.getVAFMKeepalive(), conf.getVAFMOpusBitrate(), conf.getVAFMDebug());
	}
#endif
	else {
		LogError("Invalid FM network protocol specified - %s", conf.getProtocol().c_str());
		return 1;
	}

	ret = network->open();
	if (!ret)
		return 1;

	CStopWatch stopWatch;
	stopWatch.start();
	CASLControl* aslControl = conf.getProtocol() == "IAX" ?
		new CASLControl(static_cast<CIAXNetwork*>(network), conf.getIAXVoicePrompts(), conf.getIAXVoicePath()) : nullptr;
	CIAXNetwork* iaxNetwork = conf.getProtocol() == "IAX" ? static_cast<CIAXNetwork*>(network) : nullptr;
	CActivityPublisher activity;
	unsigned int rfTxHoldMs = 0U;
	bool rfActive = false;
	if (iaxNetwork != nullptr)
		activity.update(false, false, false, false, *iaxNetwork, false);

	LogMessage("FMGateway-%s is starting", VERSION);
	LogMessage("Built %s %s (GitID #%.7s)", __TIME__, __DATE__, gitversion);

	while (!m_killed) {
		std::deque<std::string> pendingCommands;
		{
			std::lock_guard<std::mutex> lock(g_commandMutex);
			pendingCommands.swap(g_commands);
		}
		for (const std::string& command : pendingCommands) {
			const bool accepted = aslControl != nullptr && aslControl->executeMQTTCommand(command);
			LogInfo("ASL MQTT command '%s': %s", command.c_str(), accepted ? "accepted" : "invalid");
			if (m_mqtt != nullptr) m_mqtt->publish("response", accepted ? "OK" : "KO");
		}
		float buffer[BUFFER_LENGTH];

		NETWORK_TYPE type = localNetwork.readType();

		switch (type) {
		case NETWORK_TYPE::START: {
				rfActive = true;
				std::string callsign = localNetwork.readStart();
				if (aslControl != nullptr)
					aslControl->begin();
				network->writeStart(callsign);
			}
			break;

		case NETWORK_TYPE::DATA: {
				unsigned int n = localNetwork.readData(buffer, BUFFER_LENGTH);
				if (aslControl != nullptr && n > 0U) {
					std::vector<float> delayed;
					aslControl->process(buffer, n, delayed);
					if (!delayed.empty() && !aslControl->suppressAudio())
						network->writeData(delayed.data(), unsigned(delayed.size()));
				} else if (n > 0U) {
					network->writeData(buffer, n);
				}
			}
			break;

		case NETWORK_TYPE::END: {
				rfActive = false;
				localNetwork.readEnd();
				if (aslControl != nullptr) {
					std::vector<float> tail;
					aslControl->end(tail);
					if (!aslControl->suppressAudio()) {
						for (unsigned int pos = 0U; pos < tail.size(); pos += 160U) {
							const unsigned int length = unsigned(tail.size() - pos) > 160U ? 160U : unsigned(tail.size() - pos);
							network->writeData(tail.data() + pos, length);
						}
					}
				}
				network->writeEnd();
			}
			break;

		default:
			break;
		}

		unsigned int n = network->readData(buffer, BUFFER_LENGTH);
		if (n > 0U)
			localNetwork.writeData(buffer, n);

		unsigned int ms = stopWatch.elapsed();
		stopWatch.start();

		localNetwork.clock(ms);
		if (aslControl != nullptr)
			aslControl->clock(ms);

		network->clock(ms);
		if (aslControl != nullptr)
			aslControl->serviceVoice(ms, rfActive, n > 0U, localNetwork);
		if (iaxNetwork != nullptr) {
			const bool promptAudio = aslControl != nullptr && aslControl->isVoicePlaying();
			if (n > 0U || promptAudio)
				rfTxHoldMs = 300U;
			else if (rfTxHoldMs > ms)
				rfTxHoldMs -= ms;
			else
				rfTxHoldMs = 0U;
			activity.update(rfActive, rfTxHoldMs > 0U,
				iaxNetwork->isRemoteKeyed(), iaxNetwork->isTransmittingToIAX(),
				*iaxNetwork, promptAudio);
		}

		if (ms < 10U)
			CThread::sleep(10U);
	}

	LogInfo("FMGateway is stopping");
	if (iaxNetwork != nullptr)
		activity.update(false, false, false, false, *iaxNetwork, false, false);

	localNetwork.close();
	delete aslControl;

	network->close();
	delete network;

	return 0;
}
