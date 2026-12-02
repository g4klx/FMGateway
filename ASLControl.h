/*
 * ASL RF command and DTMF audio processing.
 * The Goertzel recurrence follows the MMDVM FMCTCSSRX approach,
 * adapted from a single CTCSS bin to the eight DTMF frequencies.
 * Copyright (C) 2026 ZUM Radio, Inc.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef ASLControl_H
#define ASLControl_H

#include <array>
#include <chrono>
#include <deque>
#include <map>
#include <string>
#include <vector>

class CIAXNetwork;
class CFMNetwork;

class CASLControl {
public:
	explicit CASLControl(CIAXNetwork* network, bool voicePrompts = false, const std::string& voicePath = "./voice");
	// Called for every RF start. A partial command survives PTT changes.
	void begin();
	// Returns delayed audio in out; detects commands even when IAX is idle.
	void process(const float* audio, unsigned int count, std::vector<float>& out);
	// Flush delayed speech at RF unkey; do not clear a partial ASL command.
	void end(std::vector<float>& out);
	void clock(unsigned int ms);
	// Pump optional prerecorded local-only RF voice, never into IAX.
	void serviceVoice(unsigned int ms, bool rfActive, bool inboundAudio, CFMNetwork& localNetwork);
	// Suppress transmission after * until this RF transmission has ended.
	bool suppressAudio() const { return m_mutePTT || !m_command.empty(); }
	bool isVoicePlaying() const { return m_voiceClockArmed && !m_playing.empty(); }
	// Execute an MQTT control request on the gateway's main loop.
	bool executeMQTTCommand(const std::string& text);

private:
	static const unsigned int BLOCK = 160U;
	static const unsigned int LOOKAHEAD_BLOCKS = 5U;
	struct AudioBlock {
		std::array<float, BLOCK> samples;
		unsigned int count;
		bool mute;
	};
	CIAXNetwork* m_network;
	std::array<float, BLOCK> m_input;
	unsigned int m_inputCount;
	std::deque<AudioBlock> m_pending;
	char m_candidate;
	unsigned int m_stable;
	unsigned int m_absent;
	bool m_emitted;
	std::string m_command;
	unsigned int m_commandAgeMs;
	std::string m_lastNode;
	bool m_mutePTT;
	bool m_voiceEnabled;
	std::string m_voicePath;
	std::map<std::string, std::vector<float>> m_clips;
	std::deque<std::vector<float>> m_announcements;
	std::vector<float> m_playing;
	unsigned int m_playPos;
	std::chrono::steady_clock::time_point m_nextVoiceSend;
	bool m_voiceClockArmed;
	unsigned int m_idleMs;
	int m_lastLinkState;
	std::chrono::steady_clock::time_point m_voiceFirstSend;
	std::chrono::steady_clock::time_point m_voiceLastSend;
	unsigned int m_voiceFrames;
	unsigned int m_voiceMaxGapMs;
	unsigned int m_voiceGapsOver30Ms;
	unsigned int m_voiceGapsOver50Ms;
	unsigned int m_voiceBursts;
	unsigned int m_voiceSlowLoopTicks;
	unsigned int m_voiceMaxLoopMs;

	char detect() const;
	void completeBlock(unsigned int count, std::vector<float>& out);
	void drain(std::vector<float>& out);
	void digit(char value);
	void executeCommand();
	bool readClip(const std::string& name, std::vector<float>& clip);
	void clearVoice();
	void resetVoiceTiming();
	void reportVoiceTiming(const char* reason);
	void queueVoice(const std::string& phrase, const std::string& node = std::string(), unsigned int preRollMs = 500U);
};

#endif
