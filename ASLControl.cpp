/*
 * AllStarLink RF DTMF control.  Goertzel algorithm adapted from the
 * MMDVM project's FMCTCSSRX.cpp, by Jonathan Naylor G4KLX (GPLv2).
 * Copyright (C) 2026 ZUM Radio, Inc.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "ASLControl.h"
#include "IAXNetwork.h"
#include "FMNetwork.h"
#include "Log.h"

#include <cassert>
#include <cmath>
#include <algorithm>
#include <fstream>
#include <cstdint>
#include <cstring>
#include <utility>

static const double DTMF_FREQ[8U] = {
	697.0, 770.0, 852.0, 941.0, 1209.0, 1336.0, 1477.0, 1633.0
};
static const char DTMF_KEYS[4U][4U] = {
	{'1', '2', '3', 'A'}, {'4', '5', '6', 'B'},
	{'7', '8', '9', 'C'}, {'*', '0', '#', 'D'}
};

// V004 instrumentation: FMGateway creates only one CASLControl instance.
// Track candidate tones independently from the unchanged acceptance logic.
// A candidate must persist for at least three blocks before it is logged.
struct DTMFDiagnostic {
	char candidate;
	unsigned int blocks;
	unsigned int passed;
	unsigned int lowLevelFails;
	unsigned int highLevelFails;
	unsigned int twistFails;
	unsigned int competitionFails;
	double minTwist;
	double maxTwist;
};

static DTMFDiagnostic diagnostic = {'\0', 0U, 0U, 0U, 0U, 0U, 0U, 0.0, 0.0};

static void diagnosticFlush()
{
	if (diagnostic.blocks >= 3U) {
		LogInfo("ASL DTMF diag %c: blocks=%u pass=%u low_fail=%u high_fail=%u "
			"twist_fail=%u compete_fail=%u twist_dB=%.1f..%.1f",
			diagnostic.candidate, diagnostic.blocks, diagnostic.passed,
			diagnostic.lowLevelFails, diagnostic.highLevelFails,
			diagnostic.twistFails, diagnostic.competitionFails,
			diagnostic.minTwist, diagnostic.maxTwist);
	}
	diagnostic = {'\0', 0U, 0U, 0U, 0U, 0U, 0U, 0.0, 0.0};
}

CASLControl::CASLControl(CIAXNetwork* network, bool voicePrompts, const std::string& voicePath) :
	m_network(network), m_input(), m_inputCount(0U), m_pending(),
	m_candidate('\0'), m_stable(0U), m_absent(0U), m_emitted(false),
	m_command(), m_commandAgeMs(0U), m_lastNode(), m_mutePTT(false),
	m_voiceEnabled(voicePrompts), m_voicePath(voicePath), m_clips(),
	m_announcements(), m_playing(), m_playPos(0U),
	m_nextVoiceSend(), m_voiceClockArmed(false),
	m_idleMs(0U), m_lastLinkState(int(network->getLinkStatus())),
	m_voiceFirstSend(), m_voiceLastSend(), m_voiceFrames(0U),
	m_voiceMaxGapMs(0U), m_voiceGapsOver30Ms(0U),
	m_voiceGapsOver50Ms(0U), m_voiceBursts(0U),
	m_voiceSlowLoopTicks(0U), m_voiceMaxLoopMs(0U)
{
	assert(network != nullptr);
	if (m_voiceEnabled)
		LogInfo("ASL voice prompts enabled: %s", m_voicePath.c_str());
}

void CASLControl::begin()
{
	// A command may cross PTT releases. Suppress the entirety of the
	// next RF transmission if we are still collecting its digits.
	m_mutePTT = !m_command.empty();
}

char CASLControl::detect() const
{
	// MMDVM FMCTCSSRX's q0 = sample + 2*cos(w)*q1 - q2,
	// and power = q0*q0 + q1*q1 - 2*cos(w)*q0*q1.
	const double pi = 3.14159265358979323846;
	double power[8U];
	double energy = 0.0;
	for (unsigned int n = 0U; n < BLOCK; n++)
		energy += double(m_input[n]) * double(m_input[n]);
	if (energy < 0.0001) {
		diagnosticFlush();
		return '\0';
	}
	for (unsigned int i = 0U; i < 8U; i++) {
		const double coefficient = 2.0 * std::cos(2.0 * pi * DTMF_FREQ[i] / 8000.0);
		double q0 = 0.0;
		double q1 = 0.0;
		for (unsigned int n = 0U; n < BLOCK; n++) {
			const double q2 = q1;
			q1 = q0;
			q0 = double(m_input[n]) + coefficient * q1 - q2;
		}
		power[i] = q0*q0 + q1*q1 - coefficient*q0*q1;
	}
	unsigned int row = 0U;
	unsigned int col = 4U;
	for (unsigned int i = 1U; i < 4U; i++) {
		if (power[i] > power[row]) row = i;
		if (power[i + 4U] > power[col]) col = i + 4U;
	}
	// V005: the E04 FM audio path measured up to +8.0 dB of twist on
	// valid DTMF from the first test radio. Preserve the competition
	// rejection and three-block confirmation while allowing 9.03 dB.
	const bool lowOk  = power[row] >= 0.05 * energy * BLOCK;
	const bool highOk = power[col] >= 0.05 * energy * BLOCK;
	const bool twistOk = power[row] <= 8.0 * power[col] && power[col] <= 8.0 * power[row];
	bool competitionOk = true;
	for (unsigned int i = 0U; i < 4U; i++) {
		if (i != row && power[i]*3.0 > power[row]) competitionOk = false;
		if (i + 4U != col && power[i + 4U]*3.0 > power[col]) competitionOk = false;
	}
	const char found = DTMF_KEYS[row][col - 4U];
	// Very weak/noisy block: not reliable enough to group as a tone.
	if (power[row] < 0.015 * energy * BLOCK || power[col] < 0.015 * energy * BLOCK) {
		diagnosticFlush();
	} else {
		if (diagnostic.candidate != found)
			diagnosticFlush();
		if (diagnostic.blocks == 0U)
			diagnostic.candidate = found;
		const double twist = 10.0 * std::log10(power[row] / power[col]);
		if (diagnostic.blocks == 0U) {
			diagnostic.minTwist = twist;
			diagnostic.maxTwist = twist;
		} else {
			if (twist < diagnostic.minTwist) diagnostic.minTwist = twist;
			if (twist > diagnostic.maxTwist) diagnostic.maxTwist = twist;
		}
		diagnostic.blocks++;
		if (!lowOk) diagnostic.lowLevelFails++;
		if (!highOk) diagnostic.highLevelFails++;
		if (!twistOk) diagnostic.twistFails++;
		if (!competitionOk) diagnostic.competitionFails++;
		if (lowOk && highOk && twistOk && competitionOk) diagnostic.passed++;
	}
	return lowOk && highOk && twistOk && competitionOk ? found : '\0';
}

void CASLControl::digit(char value)
{
	LogInfo("ASL RF DTMF: %c", value);
	if (value == '*') {
		// The 100 ms delay still holds the onset of this DTMF tone.  Mute
		// every buffered frame and the rest of this PTT, including clicks
		// and non-DTMF audio between digits.
		m_mutePTT = true;
		for (AudioBlock& pending : m_pending) pending.mute = true;
		m_command.clear();
		m_commandAgeMs = 0U;
		m_command = "*";
		return;
	}
	if (value == '#') {
		// As in app_rpt, # clears a local function sequence.
		m_command.clear();
		return;
	}
	if (m_command.empty())
		return;
	if (m_command.size() >= 12U) {
		m_command.clear();
		return;
	}
	m_command += value;
	m_commandAgeMs = 0U;
	// These local functions take no node argument. Unlike *1/*2/*3,
	// they should not wait for the interdigit timeout.
	if (m_command == "*70" || m_command == "*71" ||
	    m_command == "*72" || m_command == "*73" || m_command == "*74")
		executeCommand();
}

void CASLControl::executeCommand()
{
	if (m_command.size() < 3U) {
		m_command.clear();
		return;
	}
	if (m_command == "*70") {
		m_command.clear();
		m_network->logLocalStatus();
		clearVoice();
		if (!m_network->isRegistered())
			queueVoice("not_registered");
		else if (m_network->isConnected())
			queueVoice(m_network->isMonitor() ? "monitoring_node" : "connected_to_node", m_network->getDestinationId());
		else if (m_network->getLinkStatus() == IAXS_CONNECTING)
			queueVoice("connecting_to_node", m_network->getDestinationId());
		else
			queueVoice("not_connected");
		return;
	}
	if (m_command == "*71") {
		m_command.clear();
		const bool success = m_network->disconnectAll();
		LogInfo("ASL DTMF disconnect all: %s", success ? "completed" : "rejected");
		if (success) {
			m_lastLinkState = int(m_network->getLinkStatus());
			clearVoice();
			queueVoice("all_links_disconnected");
		}
		return;
	}
	if (m_command == "*72") {
		m_command.clear();
		const std::string& last = m_network->getLastConnectedNode();
		LogInfo("ASL *72: last connected node %s", last.empty() ? "none" : last.c_str());
		clearVoice();
		if (last.empty())
			queueVoice("not_connected");
		else
			queueVoice("last_connected_node", last);
		return;
	}
	if (m_command == "*73") {
		m_command.clear();
		m_network->logExtendedStatus();
		clearVoice();
		if (!m_network->isRegistered())
			queueVoice("not_registered");
		else if (m_network->isConnected())
			queueVoice(m_network->isMonitor() ? "monitoring_node" : "connected_to_node", m_network->getDestinationId());
		else if (m_network->getLinkStatus() == IAXS_CONNECTING)
			queueVoice("connecting_to_node", m_network->getDestinationId());
		else
			queueVoice("not_connected");
		return;
	}
	if (m_command == "*74") {
		m_command.clear();
		const bool success = m_network->reconnectLastNode();
		LogInfo("ASL *74: reconnect last node %s", success ? "requested" : "rejected");
		if (success) {
			clearVoice();
			queueVoice("connecting_to_node", m_network->getDestinationId());
		}
		return;
	}
	const char operation = m_command[1U];
	std::string node = m_command.substr(2U);
	m_command.clear();
	if (operation != '1' && operation != '2' && operation != '3')
		return;
	if (node == "0") node = m_lastNode;
	if (node.empty()) return;
	for (char ch : node) {
		if (ch < '0' || ch > '9') return;
	}
	bool success = false;
	if (operation == '1')
		success = m_network->disconnectNode(node);
	else
		success = m_network->connectNode(node, operation == '2');
	if (success) m_lastNode = node;
	if (success) {
		clearVoice();
		if (operation == '1') {
			m_lastLinkState = int(m_network->getLinkStatus());
			queueVoice("disconnected");
		} else {
			queueVoice("connecting_to_node", node);
		}
	}
	LogInfo("ASL DTMF %s node %s: %s",
		operation == '1' ? "disconnect" : (operation == '2' ? "monitor" : "connect"),
		node.c_str(), success ? "requested" : "rejected");
}

bool CASLControl::executeMQTTCommand(const std::string& text)
{
	// Do not replace an unfinished RF keypad sequence.
	if (!m_command.empty()) return false;
	std::string digits;
	if (text == "disconnect") digits = "*71";
	else if (text == "status") digits = "*70";
	else if (text == "last") digits = "*72";
	else if (text == "extended") digits = "*73";
	else if (text == "reconnect") digits = "*74";
	else if (text.compare(0U, 8U, "connect ") == 0) digits = "*3" + text.substr(8U);
	else if (text.compare(0U, 8U, "monitor ") == 0) digits = "*2" + text.substr(8U);
	else if (text.compare(0U, 5U, "dtmf ") == 0) digits = text.substr(5U);
	else return false;
	if (digits.size() < 3U || digits.size() > 12U || digits[0U] != '*' ||
	    (digits[1U] != '1' && digits[1U] != '2' && digits[1U] != '3' && digits[1U] != '7')) return false;
	if (digits[1U] == '7') {
		if (digits.size() != 3U || digits[2U] < '0' || digits[2U] > '4') return false;
	} else {
		if (digits.size() == 2U) return false;
		for (unsigned int i = 2U; i < digits.size(); ++i)
			if (digits[i] < '0' || digits[i] > '9') return false;
	}
	// Reuse the exact RF command execution path and local voice prompts.
	m_command = digits;
	m_commandAgeMs = 0U;
	executeCommand();
	return true;
}

void CASLControl::drain(std::vector<float>& out)
{
	if (m_pending.empty()) return;
	const AudioBlock& block = m_pending.front();
	for (unsigned int n = 0U; n < block.count; n++)
		out.push_back(block.mute ? 0.0F : block.samples[n]);
	m_pending.pop_front();
}

void CASLControl::completeBlock(unsigned int count, std::vector<float>& out)
{
	AudioBlock block;
	block.samples = m_input;
	block.count = count;
	block.mute = m_mutePTT || !m_command.empty();
	m_pending.push_back(block);
	const char value = detect();
	if (value == '\0') {
		if (++m_absent >= 2U) {
			m_candidate = '\0';
			m_stable = 0U;
			m_emitted = false;
		}
	} else {
		m_absent = 0U;
		if (value != m_candidate) {
			m_candidate = value;
			m_stable = 1U;
			m_emitted = false;
		} else if (m_stable < 3U) {
			m_stable++;
		}
		if (m_stable >= 3U && !m_emitted) {
			digit(value);
			m_emitted = true;
		}
	}
	if (m_mutePTT || !m_command.empty() || m_stable >= 2U ||
	    (m_candidate != '\0' && m_absent < 2U && m_emitted)) {
		// Mark the buffered onset and tail before any audio leaves FMGateway.
		for (AudioBlock& pending : m_pending) pending.mute = true;
	}
	while (m_pending.size() > LOOKAHEAD_BLOCKS) drain(out);
}

void CASLControl::process(const float* audio, unsigned int count, std::vector<float>& out)
{
	assert(audio != nullptr);
	for (unsigned int n = 0U; n < count; n++) {
		m_input[m_inputCount++] = audio[n];
		if (m_inputCount == BLOCK) {
			completeBlock(BLOCK, out);
			m_inputCount = 0U;
		}
	}
}

void CASLControl::end(std::vector<float>& out)
{
	if (m_inputCount != 0U) {
		const unsigned int valid = m_inputCount;
		for (unsigned int n = valid; n < BLOCK; n++) m_input[n] = 0.0F;
		completeBlock(valid, out);
		m_inputCount = 0U;
	}
	while (!m_pending.empty()) drain(out);
	diagnosticFlush();
	m_candidate = '\0';
	m_stable = 0U;
	m_absent = 0U;
	m_emitted = false;
}

void CASLControl::clock(unsigned int ms)
{
	if (m_command.empty()) return;
	// ASL commands may span PTT transmissions. Allow a deliberate pause
	// between digits without discarding a partially entered command.
	static const unsigned int INTERDIGIT_TIMEOUT_MS = 6000U;
	if (ms >= INTERDIGIT_TIMEOUT_MS || m_commandAgeMs >= INTERDIGIT_TIMEOUT_MS - ms) {
		executeCommand();
		m_commandAgeMs = 0U;
	} else {
		m_commandAgeMs += ms;
	}
}

static unsigned int wavLE16(const unsigned char* bytes)
{
	return unsigned(bytes[0U]) | (unsigned(bytes[1U]) << 8U);
}

static unsigned int wavLE32(const unsigned char* bytes)
{
	return unsigned(bytes[0U]) | (unsigned(bytes[1U]) << 8U) |
		(unsigned(bytes[2U]) << 16U) | (unsigned(bytes[3U]) << 24U);
}

bool CASLControl::readClip(const std::string& name, std::vector<float>& clip)
{
	const auto existing = m_clips.find(name);
	if (existing != m_clips.end()) {
		clip = existing->second;
		return true;
	}
	const std::string separator = m_voicePath.empty() ||
		m_voicePath.back() == '/' || m_voicePath.back() == '\\' ? "" : "/";
	const std::string path = m_voicePath + separator + name + ".wav";
	std::ifstream input(path.c_str(), std::ios::binary);
	unsigned char riff[12U] = {0U};
	if (!input.read(reinterpret_cast<char*>(riff), sizeof(riff)) ||
		std::memcmp(riff, "RIFF", 4U) != 0 || std::memcmp(riff + 8U, "WAVE", 4U) != 0) {
		LogWarning("ASL voice: missing or invalid WAV %s", path.c_str());
		return false;
	}
	bool formatOK = false;
	bool dataOK = false;
	while (input.good()) {
		unsigned char header[8U];
		if (!input.read(reinterpret_cast<char*>(header), sizeof(header)))
			break;
		const unsigned int length = wavLE32(header + 4U);
		if (std::memcmp(header, "fmt ", 4U) == 0) {
			if (length < 16U || length > 4096U) break;
			unsigned char fmt[16U];
			if (!input.read(reinterpret_cast<char*>(fmt), sizeof(fmt))) break;
			formatOK = wavLE16(fmt) == 1U && wavLE16(fmt + 2U) == 1U &&
				wavLE32(fmt + 4U) == 8000U && wavLE16(fmt + 14U) == 16U;
			input.seekg(std::streamoff(length - 16U), std::ios::cur);
		} else if (std::memcmp(header, "data", 4U) == 0) {
			// 30-second per-clip cap keeps corrupt WAVs from exhausting RAM.
			if (!formatOK || length == 0U || (length & 1U) != 0U || length > 480000U)
				break;
			std::vector<unsigned char> pcm(length);
			if (!input.read(reinterpret_cast<char*>(pcm.data()), length)) break;
			clip.reserve(length / 2U);
			for (unsigned int i = 0U; i < length; i += 2U) {
				const int16_t sample = int16_t(wavLE16(pcm.data() + i));
				clip.push_back(float(sample) / 32768.0F);
			}
			dataOK = true;
			break;
		} else {
			input.seekg(std::streamoff(length), std::ios::cur);
		}
		if ((length & 1U) != 0U) input.seekg(1, std::ios::cur);
	}
	if (!dataOK) {
		LogWarning("ASL voice: expected 8 kHz mono PCM16 WAV: %s", path.c_str());
		return false;
	}
	// TTS files can contain over a second of trailing silence. Trim
	// silence relative to each clip's own peak so a globally attenuated
	// (-12 dB, for example) voice bank behaves exactly like the original.
	float peak = 0.0F;
	for (float sample : clip) {
		const float magnitude = std::fabs(sample);
		if (magnitude > peak)
			peak = magnitude;
	}
	if (peak > 0.0001F) {
		// Keep soft consonants and faded word endings. The previous 1.5%
		// threshold with 40/50 ms margins sounded too tightly gated.
		const float threshold = peak * 0.004F; // about 48 dB below peak
		unsigned int first = 0U;
		while (first < clip.size() && std::fabs(clip[first]) < threshold)
			first++;
		if (first < clip.size()) {
			unsigned int last = unsigned(clip.size()) - 1U;
			while (last > first && std::fabs(clip[last]) < threshold)
				last--;
			const unsigned int start = first > 640U ? first - 640U : 0U; // 80 ms
			const unsigned int finish = last + 961U < clip.size() ?
				last + 961U : unsigned(clip.size()); // 120 ms
			if (start > 0U || finish < clip.size()) {
				LogInfo("ASL voice: trimmed %s from %.2f to %.2f seconds",
					name.c_str(), double(clip.size()) / 8000.0, double(finish - start) / 8000.0);
				clip = std::vector<float>(clip.begin() + start, clip.begin() + finish);
			}
		}
	}
	m_clips[name] = clip;
	return true;
}

void CASLControl::clearVoice()
{
	if (m_voiceFrames > 0U)
		reportVoiceTiming("cancelled");
	m_announcements.clear();
	m_playing.clear();
	m_playPos = 0U;
	m_voiceClockArmed = false;
	m_idleMs = 0U;
	resetVoiceTiming();
}

void CASLControl::resetVoiceTiming()
{
	m_voiceFrames = 0U;
	m_voiceMaxGapMs = 0U;
	m_voiceGapsOver30Ms = 0U;
	m_voiceGapsOver50Ms = 0U;
	m_voiceBursts = 0U;
	m_voiceSlowLoopTicks = 0U;
	m_voiceMaxLoopMs = 0U;
}

void CASLControl::reportVoiceTiming(const char* reason)
{
	if (m_voiceFrames == 0U)
		return;
	const auto now = std::chrono::steady_clock::now();
	const auto span = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_voiceFirstSend).count();
	LogInfo("ASL voice timing (%s): frames=%u nominal_ms=%u elapsed_ms=%lld max_gap_ms=%u gaps>30ms=%u gaps>50ms=%u bursts<5ms=%u slow_loops>30ms=%u max_loop_ms=%u",
		reason, m_voiceFrames, m_voiceFrames * 20U, static_cast<long long>(span),
		m_voiceMaxGapMs, m_voiceGapsOver30Ms, m_voiceGapsOver50Ms,
		m_voiceBursts, m_voiceSlowLoopTicks, m_voiceMaxLoopMs);
}

void CASLControl::queueVoice(const std::string& phrase, const std::string& node, unsigned int preRollMs)
{
	if (!m_voiceEnabled || m_announcements.size() >= 8U)
		return;
	// Prime the modem and transmitter before the first spoken syllable.
	// Otherwise the RF key-up can swallow "disconn" from "disconnected".
	LogInfo("ASL voice: %s pre-roll %u ms", phrase.c_str(), preRollMs);
	std::vector<float> audio(preRollMs * 8U, 0.0F);
	auto appendClip = [this, &audio](const std::string& name) -> bool {
		std::vector<float> clip;
		if (!readClip(name, clip)) return false;
		audio.insert(audio.end(), clip.begin(), clip.end());
		audio.insert(audio.end(), 800U, 0.0F); // 100 ms gap
		return true;
	};
	if (!appendClip(phrase)) return;
	if (!node.empty()) {
		if (node.length() > 12U) return;
		static const char* DIGIT_WORDS[10U] = {
			"zero", "one", "two", "three", "four", "five",
			"six", "seven", "eight", "nine"
		};
		for (char digit : node) {
			if (digit < '0' || digit > '9' || !appendClip(DIGIT_WORDS[digit - '0']))
				return;
		}
	}
	audio.insert(audio.end(), 1600U, 0.0F); // 200 ms release
	m_announcements.push_back(std::move(audio));
}

void CASLControl::serviceVoice(unsigned int ms, bool rfActive, bool inboundAudio, CFMNetwork& localNetwork)
{
	if (!m_voiceEnabled) return;
	const int state = int(m_network->getLinkStatus());
	if (state != m_lastLinkState) {
		// A stale "connecting" announcement must never play after
		// connection acceptance or disconnection.
		if (state == int(IAXS_CONNECTED) || state == int(IAXS_REGISTERED) ||
		    state == int(IAXS_DISCONNECTED))
			clearVoice();
		if (state == int(IAXS_CONNECTED))
			queueVoice(m_network->isMonitor() ? "monitoring_node" : "connected_to_node", m_network->getDestinationId());
		else if (m_lastLinkState == int(IAXS_CONNECTED) && state == int(IAXS_REGISTERED))
			// Remote hangup: allow extra RF turnaround before speaking.
			// Local *71 already uses the normal 500 ms pre-roll.
			queueVoice("disconnected", std::string(), 1500U);
		m_lastLinkState = state;
	}
	// Never transmit local announcements while either side is talking.
	if (rfActive || inboundAudio || m_network->isRemoteKeyed()) {
		m_idleMs = 0U;
		m_voiceClockArmed = false;
		// Preserve and restart an interrupted prompt after the channel
		// becomes quiet. The previous implementation discarded its tail.
		if (m_playPos != 0U) {
			reportVoiceTiming("interrupted");
			resetVoiceTiming();
			LogInfo("ASL voice: interrupted at %u/%u samples (RF=%u inbound=%u IAXkey=%u); waiting to retry",
				m_playPos, unsigned(m_playing.size()), rfActive ? 1U : 0U,
				inboundAudio ? 1U : 0U, m_network->isRemoteKeyed() ? 1U : 0U);
			m_playPos = 0U;
		}
		return;
	}
	if (ms >= 5000U - m_idleMs)
		m_idleMs = 5000U;
	else
		m_idleMs += ms;
	if (m_idleMs < 1200U) return;
	if (m_playing.empty()) {
		if (m_announcements.empty()) return;
		m_playing = std::move(m_announcements.front());
		m_announcements.pop_front();
		m_playPos = 0U;
		m_voiceClockArmed = false;
	}
	if (!m_voiceClockArmed) {
		LogInfo("ASL voice: starting %u samples (%.2f s)", unsigned(m_playing.size()),
			double(m_playing.size()) / 8000.0);
		m_nextVoiceSend = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
		m_voiceClockArmed = true;
	}
	if (ms > 30U)
		m_voiceSlowLoopTicks++;
	if (ms > m_voiceMaxLoopMs)
		m_voiceMaxLoopMs = ms;
	// Absolute monotonic deadlines prevent cumulative integer truncation
	// when the main loop wakes about every 10.6 ms (Windows or Linux).
	// Catch up at most two frames per pass, preserving buffer order.
	for (unsigned int sent = 0U; sent < 2U &&
	     std::chrono::steady_clock::now() >= m_nextVoiceSend; sent++) {
		m_nextVoiceSend += std::chrono::milliseconds(20);
		float frame[160U] = {0.0F};
		for (unsigned int i = 0U; i < 160U && m_playPos < m_playing.size(); i++)
			frame[i] = m_playing[m_playPos++];
		if (!localNetwork.writeData(frame, 160U)) {
			LogWarning("ASL voice: unable to send local announcement audio");
			clearVoice();
			return;
		}
		const auto sentAt = std::chrono::steady_clock::now();
		if (m_voiceFrames == 0U) {
			m_voiceFirstSend = sentAt;
		} else {
			const auto interval = std::chrono::duration_cast<std::chrono::milliseconds>(sentAt - m_voiceLastSend).count();
			const unsigned int gapMs = interval < 0 ? 0U : unsigned(interval);
			if (gapMs > m_voiceMaxGapMs) m_voiceMaxGapMs = gapMs;
			if (gapMs > 30U) m_voiceGapsOver30Ms++;
			if (gapMs > 50U) m_voiceGapsOver50Ms++;
			if (gapMs < 5U) m_voiceBursts++;
		}
		m_voiceLastSend = sentAt;
		m_voiceFrames++;
		if (m_playPos >= m_playing.size()) {
			reportVoiceTiming("completed");
			resetVoiceTiming();
			LogInfo("ASL voice: completed %u samples", unsigned(m_playing.size()));
			m_playing.clear();
			m_playPos = 0U;
			m_voiceClockArmed = false;
			m_idleMs = 0U;
			return;
		}
	}
}
