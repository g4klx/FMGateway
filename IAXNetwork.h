/*
 *   Copyright (C) 2020,2021,2023,2024 by Jonathan Naylor G4KLX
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

#ifndef	IAXNetwork_H
#define	IAXNetwork_H

#include "Network.h"
#include "RingBuffer.h"
#include "UDPSocket.h"
#include "StopWatch.h"
#include "Timer.h"

#include <cstdint>
#include <string>
#include <random>
#include <map>
#include <deque>
#include <vector>

#if defined(_WIN32) || defined(_WIN64)
#include <wincrypt.h>
#else
#include <md5.h>
#endif

enum IAX_STATUS {
	IAXS_DISCONNECTED,
	IAXS_REGISTERING,
	IAXS_REGISTERED,
	IAXS_CONNECTING,
	IAXS_CONNECTED
};

class CIAXNetwork : public INetwork {
public:
	CIAXNetwork(const std::string& hostFile1, const std::string& hostFile2, const std::string& authAddress, unsigned short authPort, unsigned short localPort, const std::string& password, const std::string& sourceId, const std::string& destinationId, bool autoConnect, bool debug);
	virtual ~CIAXNetwork();

	virtual bool open();

	virtual void enable(bool enabled);

	virtual bool writeStart(const std::string& callsign);

	virtual bool writeData(const float* data, unsigned int nSamples);

	virtual bool writeEnd();

	virtual unsigned int readData(float* out, unsigned int nOut);

	virtual void reset();

	virtual void close();

	virtual void clock(unsigned int ms);

	virtual std::string getAddress();

	// Local ASL DTMF commands.  Remote hangup never invokes these.
	bool connectNode(const std::string& node, bool monitor);
	bool disconnectNode(const std::string& node);
	// *71 is idempotent: cancel any outstanding dial and disconnect the
	// current call without deregistering from AllStarLink.
	bool disconnectAll();
	void logLocalStatus() const;
	void logExtendedStatus();
	bool reconnectLastNode();
	bool isConnected() const { return m_status == IAXS_CONNECTED; }
	IAX_STATUS getLinkStatus() const { return m_status; }
	bool isRegistered() const { return m_registered; }
	bool isRemoteKeyed() const { return m_keyed; }
	bool isTransmittingToIAX() const { return m_txActive; }
	const std::string& getDestinationId() const { return m_destinationId; }
	const std::string& getLastConnectedNode() const { return m_lastConnectedNode; }
	bool isMonitor() const { return m_monitor; }

private:
	std::string         m_hostFile1;
	std::string         m_hostFile2;
	std::string         m_authAddress;
	unsigned short      m_authPort;
	sockaddr_storage    m_authAddr;
	unsigned int        m_authAddrLen;
	std::string         m_password;
	std::string         m_sourceId;
	std::string         m_destinationId;
	std::string         m_lastConnectedNode;
	bool                m_lastConnectedMonitor;
	bool                m_autoConnect;
	bool                m_connectRequested;
	CUDPSocket          m_socket;
	sockaddr_storage    m_serverAddr;
	unsigned int        m_serverAddrLen;
	bool                m_debug;
	bool                m_enabled;
	CRingBuffer<unsigned char> m_buffer;
	IAX_STATUS          m_status;
	CTimer              m_retryTimer;
	CTimer              m_regRefreshTimer;
	CTimer              m_pingTimer;
	bool                m_regRenewing;
	unsigned char       m_regISeqNo;
	unsigned char       m_regOSeqNo;
	unsigned int        m_refreshElapsedMs;
	unsigned int        m_maxLoopIntervalMs;
	unsigned int        m_slowLoopIntervals;
	unsigned int        m_connectionAttempts;
	bool                m_registered;
	unsigned int        m_linkSilenceMs;
	std::string         m_seed;
	CStopWatch          m_timestamp;
	unsigned short      m_sAuthCallNo;
	unsigned short      m_dAuthCallNo;
	unsigned short      m_sLinkCallNo;
	unsigned short      m_dLinkCallNo;
	unsigned char       m_iSeqNo;
	unsigned char       m_oSeqNo;
	struct SentFullFrame {
		unsigned char sequence;
		std::vector<unsigned char> bytes;
	};
	std::deque<SentFullFrame> m_sentFullFrames;
	unsigned int        m_lastVnakMs;
	unsigned char       m_lastVnakSeq;
	bool                m_haveLastVnak;
	unsigned int        m_lastSentVnakMs;
	unsigned char       m_lastSentVnakSeq;
	bool                m_haveSentVnak;
	std::string         m_callToken;
	unsigned int        m_rxJitter;
	unsigned int        m_rxLoss;
	unsigned int        m_rxFrames;
	unsigned short      m_rxDelay;
	unsigned int        m_rxDropped;
	unsigned int        m_rxOOO;
	bool                m_keyed;
	bool                m_txActive;
	bool                m_newKey1;
	bool                m_monitor;
	unsigned int        m_txVoiceTs;	// timestamp of the last voice frame sent
	unsigned int        m_txVoiceMs;	// its length in ms (samples / 8)
	unsigned int        m_txFullTs;	// timestamp of the last full voice frame sent
	std::mt19937        m_random;
	std::map<std::string, std::pair<std::string, unsigned short>> m_hosts;
#if defined(_WIN32) || defined(_WIN64)
	HCRYPTPROV          m_provider;
	bool                m_timerPeriodSet;
#endif

	bool loadHostsFile(const std::string& fileName);
	bool lookupHost();
	bool retryRegistration();
	bool renewRegistration();
	bool sendRenewalRequest();
	bool ackRenewal(const sockaddr_storage& addr, unsigned int addrLen, unsigned int ts);
	void scheduleRegistrationRefresh(unsigned int seconds);
	bool retryConnection();
	void reportStatus(const char* reason);

	bool writeNew();
	bool sendLinkFull(const unsigned char* buffer, unsigned int length);
	void acknowledgeLinkFrames(unsigned char nextExpected);
	void retransmitFromVnak(unsigned char requested);
	void requestMissingLinkFrame();
	bool writeKey(bool key);
	bool writePing(const sockaddr_storage& addr, unsigned int addrLen);
	bool writePong(const sockaddr_storage& addr, unsigned int addrLen, unsigned int ts);
	bool writeAck(const sockaddr_storage& addr, unsigned int addrLen, unsigned int ts);
	bool writeLagRq(const sockaddr_storage& addr, unsigned int addrLen);
	bool writeLagRp(const sockaddr_storage& addr, unsigned int addrLen, unsigned int ts);
	bool writeHangup();
	bool writeText(const std::string& text);
	bool writeRegReq();
	bool writeAudio(const short* audio, unsigned int length, unsigned int ts);
	bool writeMiniFrame(const short* audio, unsigned int length, unsigned int ts);

	unsigned int nextVoiceTimestamp();

	void uLawEncode(const short* audio, unsigned char* buffer, unsigned int length) const;
	void uLawDecode(const unsigned char* buffer, short* audio, unsigned int length) const;

	bool compareFrame(const unsigned char* buffer, unsigned char type1, unsigned char type2) const;

	unsigned int iaxDateTime() const;

	unsigned int setIEString(unsigned char* buffer, unsigned int& pos, unsigned char ie, const std::string& text) const;
	unsigned int setIEString(unsigned char* buffer, unsigned int& pos, unsigned char ie, const char* text, unsigned char size) const;
	unsigned int setIEUInt32(unsigned char* buffer, unsigned int& pos, unsigned char ie, uint32_t value) const;
	unsigned int setIEUInt16(unsigned char* buffer, unsigned int& pos, unsigned char ie, uint16_t value) const;
	unsigned int setIEUInt8(unsigned char* buffer, unsigned int& pos, unsigned char ie, uint8_t value) const;

	std::string getIEString(const unsigned char* buffer, unsigned int length, unsigned char ie) const;
	uint32_t    getIEUInt32(const unsigned char* buffer, unsigned int length, unsigned char ie) const;
	uint16_t    getIEUInt16(const unsigned char* buffer, unsigned int length, unsigned char ie) const;
	uint8_t     getIEUInt8(const unsigned char* buffer, unsigned int length, unsigned char ie) const;
};

#endif
