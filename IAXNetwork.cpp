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

#include "IAXNetwork.h"
#include "Utils.h"
#include "Log.h"

#include <cstdio>
#include <cassert>
#include <cstring>
#include <ctime>
#include <vector>

#if defined(_WIN32) || defined(_WIN64)
#include <windns.h>
#include <mmsystem.h>
#pragma comment(lib, "Dnsapi.lib")
#pragma comment(lib, "winmm.lib")
#else
#include <arpa/nameser.h>
#include <resolv.h>
#endif

#if !defined(_WIN32) && !defined(_WIN64)
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

const unsigned char IAX_PROTO_VERSION = 2U;

const unsigned char AST_FRAME_DTMF = 1U;
const unsigned char AST_FRAME_VOICE = 2U;
const unsigned char AST_FRAME_CONTROL = 4U;
const unsigned char AST_FRAME_IAX = 6U;
const unsigned char AST_FRAME_TEXT = 7U;
const unsigned char AST_FRAME_CNG = 10U;

const unsigned char AST_CONTROL_HANGUP = 1U;
const unsigned char AST_CONTROL_RING = 2U;
const unsigned char AST_CONTROL_RINGING = 3U;
const unsigned char AST_CONTROL_ANSWER = 4U;
const unsigned char AST_CONTROL_OPTION = 11U;
const unsigned char AST_CONTROL_KEY = 12U;
const unsigned char AST_CONTROL_UNKEY = 13U;
const unsigned char AST_CONTROL_STOP_SOUNDS = 255U;

const unsigned char AST_FORMAT_ULAW = 4U;

const unsigned short IAX_AUTH_MD5 = 2U;

const unsigned char IAX_COMMAND_NEW = 1U;
const unsigned char IAX_COMMAND_PING = 2U;
const unsigned char IAX_COMMAND_PONG = 3U;
const unsigned char IAX_COMMAND_ACK = 4U;
const unsigned char IAX_COMMAND_HANGUP = 5U;
const unsigned char IAX_COMMAND_REJECT = 6U;
const unsigned char IAX_COMMAND_ACCEPT = 7U;
const unsigned char IAX_COMMAND_AUTHREQ = 8U;
const unsigned char IAX_COMMAND_AUTHREP = 9U;
const unsigned char IAX_COMMAND_INVAL = 10U;
const unsigned char IAX_COMMAND_LAGRQ = 11U;
const unsigned char IAX_COMMAND_LAGRP = 12U;
const unsigned char IAX_COMMAND_REGREQ = 13U;
const unsigned char IAX_COMMAND_REGAUTH = 14U;
const unsigned char IAX_COMMAND_REGACK = 15U;
const unsigned char IAX_COMMAND_REGREJ = 16U;
const unsigned char IAX_COMMAND_VNAK = 18U;
const unsigned char IAX_COMMAND_CALLTOKEN = 40U;

const unsigned char IAX_IE_CALLED_NUMBER = 1U;
const unsigned char IAX_IE_CALLING_NUMBER = 2U;
const unsigned char IAX_IE_CALLING_NAME = 4U;
const unsigned char IAX_IE_CALLED_CONTEXT = 5U;
const unsigned char IAX_IE_USERNAME = 6U;
const unsigned char IAX_IE_PASSWORD = 7U;
const unsigned char IAX_IE_CAPABILITY = 8U;
const unsigned char IAX_IE_FORMAT = 9U;
const unsigned char IAX_IE_LANGUAGE = 10U;
const unsigned char IAX_IE_VERSION = 11U;
const unsigned char IAX_IE_ADSICPE = 12U;
const unsigned char IAX_IE_DNID = 13U;
const unsigned char IAX_IE_AUTHMETHODS = 14U;
const unsigned char IAX_IE_CHALLENGE = 15U;
const unsigned char IAX_IE_MD5_RESULT = 16U;
const unsigned char IAX_IE_RSA_RESULT = 17U;
const unsigned char IAX_IE_APPARENT_ADDR = 18U;
const unsigned char IAX_IE_REFRESH = 19U;
const unsigned char IAX_IE_DPSTATUS = 20U;
const unsigned char IAX_IE_CALLNO = 21U;
const unsigned char IAX_IE_CAUSE = 22U;
const unsigned char IAX_IE_IAX_UNKNOWN = 23U;
const unsigned char IAX_IE_MSGCOUNT = 24U;
const unsigned char IAX_IE_AUTOANSWER = 25U;
const unsigned char IAX_IE_MUSICONHOLD = 26U;
const unsigned char IAX_IE_TRANSFERID = 27U;
const unsigned char IAX_IE_RDNIS = 28U;
const unsigned char IAX_IE_DATETIME = 31U;
const unsigned char IAX_IE_CALLINGPRES = 38U;
const unsigned char IAX_IE_CALLINGTON = 39U;
const unsigned char IAX_IE_CALLINGTNS = 40U;
const unsigned char IAX_IE_SAMPLINGRATE = 41U;
const unsigned char IAX_IE_CAUSECODE = 42U;
const unsigned char IAX_IE_ENCRYPTION = 43U;
const unsigned char IAX_IE_ENCKEY = 44U;
const unsigned char IAX_IE_CODEC_PREFS = 45U;
const unsigned char IAX_IE_RR_JITTER = 46U;
const unsigned char IAX_IE_RR_LOSS = 47U;
const unsigned char IAX_IE_RR_PKTS = 48U;
const unsigned char IAX_IE_RR_DELAY = 49U;
const unsigned char IAX_IE_RR_DROPPED = 50U;
const unsigned char IAX_IE_RR_OOO = 51U;
const unsigned char IAX_IE_OSPTOKEN = 52U;
const unsigned char IAX_IE_CALLTOKEN = 54U;

const unsigned int BUFFER_LENGTH = 1500U;

// Extract only the peer-supplied reason information from an IAX full frame.
// Do not translate cause codes; a remote peer may omit either IE entirely.
static void logRemoteIAXCause(const unsigned char* buffer, unsigned int length,
	const char* action, const std::string& node, bool monitor)
{
	bool hasCode = false;
	unsigned int code = 0U;
	bool hasText = false;
	std::string cause;
	unsigned int pos = 12U;
	while (pos + 2U <= length) {
		const unsigned int id = buffer[pos];
		const unsigned int size = buffer[pos + 1U];
		pos += 2U;
		if (size > length - pos)
			break;
		if (id == IAX_IE_CAUSECODE && size == 1U) {
			hasCode = true;
			code = buffer[pos];
		} else if (id == IAX_IE_CAUSE) {
			hasText = true;
			for (unsigned int i = 0U; i < size && i < 120U; ++i) {
				const unsigned char c = buffer[pos + i];
				cause += c >= 32U && c <= 126U ? char(c) : '?';
			}
		}
		pos += size;
	}
	if (hasCode && hasText)
		LogWarning("IAX %s from node %s (%s): peer causecode=%u, cause=\"%s\"",
			action, node.c_str(), monitor ? "monitor" : "transceive", code, cause.c_str());
	else if (hasCode)
		LogWarning("IAX %s from node %s (%s): peer causecode=%u, cause text absent",
			action, node.c_str(), monitor ? "monitor" : "transceive", code);
	else if (hasText)
		LogWarning("IAX %s from node %s (%s): peer causecode absent, cause=\"%s\"",
			action, node.c_str(), monitor ? "monitor" : "transceive", cause.c_str());
	else
		LogWarning("IAX %s from node %s (%s): peer supplied no causecode or cause text",
			action, node.c_str(), monitor ? "monitor" : "transceive");
}

// Human-readable handshake trace. Only fixed protocol metadata is logged:
// never dump IAX payloads, CALLTOKENs, challenges, passwords or hashes.
static void logIAXHandshakeFrame(const unsigned char* buffer, unsigned int length,
	const std::string& node, bool monitor)
{
	if (length < 12U || (buffer[0U] & 0x80U) == 0U)
		return;
	const unsigned int type = buffer[10U];
	const unsigned int sub = buffer[11U];
	const char* name = nullptr;
	if (type == AST_FRAME_IAX) {
		switch (sub) {
		case IAX_COMMAND_CALLTOKEN: name = "CALLTOKEN"; break;
		case IAX_COMMAND_ACCEPT: name = "ACCEPT"; break;
		case IAX_COMMAND_AUTHREQ: name = "AUTHREQ"; break;
		case IAX_COMMAND_REJECT: name = "REJECT"; break;
		case IAX_COMMAND_HANGUP: name = "HANGUP"; break;
		case IAX_COMMAND_INVAL: name = "INVAL"; break;
		case IAX_COMMAND_VNAK: name = "VNAK"; break;
		default: break;
		}
	} else if (type == AST_FRAME_CONTROL) {
		if (sub == AST_CONTROL_ANSWER) name = "ANSWER";
		else if (sub == AST_CONTROL_HANGUP) name = "CONTROL_HANGUP";
	}
	if (name != nullptr) {
		const unsigned int src = ((static_cast<unsigned int>(buffer[0U]) << 8U) | buffer[1U]) & 0x7FFFU;
		const unsigned int dst = ((static_cast<unsigned int>(buffer[2U]) << 8U) | buffer[3U]) & 0x7FFFU;
		LogInfo("IAX trace RX %-14s node=%s mode=%s src_call=%u dst_call=%u oseq=%u iseq=%u bytes=%u",
			name, node.c_str(), monitor ? "monitor" : "transceive", src, dst,
			static_cast<unsigned int>(buffer[8U]), static_cast<unsigned int>(buffer[9U]), length);
	}
}

// Voice timestamps follow the audio, not the moment of sending: each frame is
// stamped with the previous one's timestamp plus its length (20 ms for 160
// samples).  Only if the wall clock runs further ahead than this (a real gap
// in the audio) is the timestamp resynchronised to it.  Same value and idea
// as Asterisk's chan_iax2 (MAX_TIMESTAMP_SKEW).
const unsigned int MAX_TIMESTAMP_SKEW = 160U;

struct IAXSRVRecord {
	unsigned short priority;
	unsigned short weight;
	unsigned short port;
	std::string    target;
};

static void trimTrailingDot(std::string& value)
{
	if ((value.length() > 1U) && (value[value.length() - 1U] == '.'))
		value.erase(value.length() - 1U);
}

static bool lookupIAXSRV(const std::string& name, std::vector<IAXSRVRecord>& records)
{
	records.clear();

#if defined(_WIN32) || defined(_WIN64)
	PDNS_RECORD result = nullptr;
	DNS_STATUS status = ERROR_INVALID_PARAMETER;

#if defined(UNICODE)
	std::wstring queryName(name.begin(), name.end());

	status = ::DnsQuery_W(
		queryName.c_str(),
		DNS_TYPE_SRV,
		DNS_QUERY_STANDARD,
		nullptr,
		&result,
		nullptr);
#else
	status = ::DnsQuery_A(
		name.c_str(),
		DNS_TYPE_SRV,
		DNS_QUERY_STANDARD,
		nullptr,
		&result,
		nullptr);
#endif

	if (status != ERROR_SUCCESS)
		return false;

	for (PDNS_RECORD record = result; record != nullptr; record = record->pNext) {
		if (record->wType != DNS_TYPE_SRV)
			continue;

		if (record->Flags.S.Section != DnsSectionAnswer)
			continue;

		if (record->Data.SRV.pNameTarget == nullptr)
			continue;

		IAXSRVRecord entry = {};
		entry.priority = record->Data.SRV.wPriority;
		entry.weight = record->Data.SRV.wWeight;
		entry.port = record->Data.SRV.wPort;

#if defined(UNICODE)
		const wchar_t* target = record->Data.SRV.pNameTarget;
		bool validTarget = true;

		while (*target != L'\0') {
			wchar_t ch = *target++;

			// DNS host names returned here are ASCII labels (including
			// punycode when IDN is involved).  Do not silently truncate
			// an unexpected non-ASCII UTF-16 character.
			if (ch > 0x7FU) {
				validTarget = false;
				break;
			}

			entry.target.push_back(static_cast<char>(ch));
		}

		if (!validTarget)
			continue;
#else
		entry.target = record->Data.SRV.pNameTarget;
#endif

		trimTrailingDot(entry.target);
		records.push_back(entry);
	}

	if (result != nullptr)
		::DnsFree(result, DnsFreeRecordList);
#else
	unsigned char answer[4096U];

	int length = res_query(
		name.c_str(),
		ns_c_in,
		ns_t_srv,
		answer,
		sizeof(answer));

	if (length < 0)
		return false;

	ns_msg message;
	if (ns_initparse(answer, length, &message) < 0)
		return false;

	int count = ns_msg_count(message, ns_s_an);

	for (int i = 0; i < count; i++) {
		ns_rr rr;

		if (ns_parserr(&message, ns_s_an, i, &rr) < 0)
			continue;

		if (ns_rr_type(rr) != ns_t_srv)
			continue;

		if (ns_rr_rdlen(rr) < 7U)
			continue;

		const unsigned char* data = ns_rr_rdata(rr);

		IAXSRVRecord entry;
		entry.priority = (unsigned short)((data[0U] << 8) | data[1U]);
		entry.weight = (unsigned short)((data[2U] << 8) | data[3U]);
		entry.port = (unsigned short)((data[4U] << 8) | data[5U]);

		char target[NS_MAXDNAME];

		int ret = dn_expand(
			answer,
			answer + length,
			data + 6U,
			target,
			sizeof(target));

		if (ret < 0)
			continue;

		entry.target = target;
		trimTrailingDot(entry.target);
		records.push_back(entry);
	}
#endif

	return !records.empty();
}

static bool selectIAXSRV(const std::vector<IAXSRVRecord>& records, std::mt19937& random, IAXSRVRecord& selected)
{
	if (records.empty())
		return false;

	unsigned short bestPriority = 0xFFFFU;

	for (const auto& record : records) {
		if (record.priority < bestPriority)
			bestPriority = record.priority;
	}

	std::vector<const IAXSRVRecord*> candidates;
	unsigned int totalWeight = 0U;

	for (const auto& record : records) {
		if (record.priority == bestPriority) {
			candidates.push_back(&record);
			totalWeight += record.weight;
		}
	}

	if (candidates.empty())
		return false;

	if (totalWeight == 0U) {
		std::uniform_int_distribution<unsigned int> dist(0U, (unsigned int)candidates.size() - 1U);
		selected = *candidates[dist(random)];
		return true;
	}

	std::uniform_int_distribution<unsigned int> dist(1U, totalWeight);
	unsigned int choice = dist(random);
	unsigned int running = 0U;

	for (const auto* candidate : candidates) {
		running += candidate->weight;

		if (choice <= running) {
			selected = *candidate;
			return true;
		}
	}

	selected = *candidates.back();
	return true;
}


CIAXNetwork::CIAXNetwork(const std::string& hostFile1, const std::string& hostFile2, const std::string& authAddress, unsigned short authPort, unsigned short localPort, const std::string& password, const std::string& sourceId, const std::string& destinationId, bool autoConnect, bool debug) :
	m_hostFile1(hostFile1),
	m_hostFile2(hostFile2),
	m_authAddress(authAddress),
	m_authPort(authPort),
	m_authAddr(),
	m_authAddrLen(0U),
	m_password(password),
	m_sourceId(sourceId),
	m_destinationId(destinationId),
	m_lastConnectedNode(),
	m_lastConnectedMonitor(false),
	m_autoConnect(autoConnect),
	m_connectRequested(autoConnect && !destinationId.empty()),
	m_socket(localPort),
	m_serverAddr(),
	m_serverAddrLen(0U),
	m_debug(debug),
	m_enabled(true),
	m_buffer(2000U, "FM Network"),
	m_status(IAXS_DISCONNECTED),
	m_retryTimer(1000U, 5U),
	m_regRefreshTimer(1000U, 45U),
	m_pingTimer(1000U, 2U),
	m_regRenewing(false),
	m_regISeqNo(0U),
	m_regOSeqNo(0U),
	m_refreshElapsedMs(0U),
	m_maxLoopIntervalMs(0U),
	m_slowLoopIntervals(0U),
	m_connectionAttempts(0U),
	m_registered(false),
	m_linkSilenceMs(0U),
	m_seed(),
	m_timestamp(),
	m_sAuthCallNo(0U),
	m_dAuthCallNo(0U),
	m_sLinkCallNo(0U),
	m_dLinkCallNo(0U),
	m_iSeqNo(0U),
	m_oSeqNo(0U),
	m_sentFullFrames(),
	m_lastVnakMs(0U),
	m_lastVnakSeq(0U),
	m_haveLastVnak(false),
	m_lastSentVnakMs(0U),
	m_lastSentVnakSeq(0U),
	m_haveSentVnak(false),
	m_callToken(),
	m_rxJitter(0U),
	m_rxLoss(0U),
	m_rxFrames(0U),
	m_rxDelay(0U),
	m_rxDropped(0U),
	m_rxOOO(0U),
	m_keyed(false),
	m_txActive(false),
	m_newKey1(false),
	m_monitor(false),
	m_txVoiceTs(0U),
	m_txVoiceMs(0U),
	m_txFullTs(0U),
	m_random(),
	m_hosts()
#if defined(_WIN32) || defined(_WIN64)
	, m_provider(0UL)
	, m_timerPeriodSet(false)
#endif
{
	assert(!authAddress.empty());
	assert(!password.empty());
	assert(!sourceId.empty());
	// DestinationId is optional when the user selects a target by RF DTMF.

	if (CUDPSocket::lookupDualStack(authAddress, authPort, m_authAddr, m_authAddrLen) != 0)
		m_authAddrLen = 0U;

	std::random_device rd;
	std::mt19937 mt(rd());
	m_random = mt;
}

CIAXNetwork::~CIAXNetwork()
{
}

bool CIAXNetwork::connectNode(const std::string& node, bool monitor)
{
	if (!m_registered) {
		LogWarning("ASL connect %s rejected: IAX is not registered", node.c_str());
		return false;
	}
	if (node.empty() || node.size() > 12U)
		return false;
	for (char digit : node) {
		if (digit < '0' || digit > '9')
			return false;
	}
	if (m_status == IAXS_CONNECTED || m_status == IAXS_CONNECTING || m_connectRequested) {
		if (m_destinationId == node && m_monitor == monitor &&
		    (m_status == IAXS_CONNECTED || m_status == IAXS_CONNECTING)) {
			LogInfo("ASL node %s already %s", node.c_str(),
				m_status == IAXS_CONNECTED ? "connected" : "connecting");
			return true;
		}
		LogInfo("ASL switching from node %s to %s (single connection)",
			m_destinationId.c_str(), node.c_str());
		disconnectAll();
	}
	m_destinationId = node;
	m_connectRequested = true;
	m_monitor = monitor;
	m_connectionAttempts = 0U;
	if (!retryConnection()) {
		LogWarning("ASL node %s lookup/connect failed; retry scheduled", node.c_str());
		m_retryTimer.start(15U);
	}
	return true;
}

bool CIAXNetwork::reconnectLastNode()
{
	if (m_lastConnectedNode.empty()) {
		LogInfo("ASL *74: no previously connected node");
		return false;
	}
	// Explicit reconnect means a fresh IAX call even if this node is
	// currently connected. Never leave two calls active during the change.
	if (m_status == IAXS_CONNECTED || m_status == IAXS_CONNECTING)
		disconnectAll();
	return connectNode(m_lastConnectedNode, m_lastConnectedMonitor);
}

bool CIAXNetwork::disconnectNode(const std::string& node)
{
	if (node != m_destinationId ||
	    (m_status != IAXS_CONNECTED && m_status != IAXS_CONNECTING))
		return false;
	return disconnectAll();
}

bool CIAXNetwork::disconnectAll()
{
	// A local *71 must stop retries too, even when DNS lookup has failed
	// and the link has not yet reached CONNECTING.
	if (m_status == IAXS_CONNECTED ||
	    (m_status == IAXS_CONNECTING && m_dLinkCallNo != 0U))
		writeHangup();
	const bool wasActive = m_connectRequested || m_status == IAXS_CONNECTED ||
		m_status == IAXS_CONNECTING;
	if (m_registered)
		m_status = IAXS_REGISTERED;
	m_connectRequested = false;
	// Registration is independent of the call. Do not interrupt an
	// in-progress registration or its recovery timer.
	if (m_registered)
		m_retryTimer.stop();
	m_pingTimer.stop();
	m_buffer.clear();
	m_keyed = false;
	m_txActive = false;
	m_newKey1 = false;
	m_monitor = false;
	m_linkSilenceMs = 0U;
	if (wasActive)
		reportStatus("local_disconnect");
	return true;
}

void CIAXNetwork::logLocalStatus() const
{
	if (!m_registered) {
		LogInfo("ASL *70: IAX not registered; no active node");
		return;
	}
	if (m_status == IAXS_CONNECTED) {
		LogInfo("ASL *70: connected to node %s (%s)", m_destinationId.c_str(),
			m_monitor ? "monitor" : "transceive");
	} else if (m_connectRequested) {
		LogInfo("ASL *70: connecting to node %s", m_destinationId.c_str());
	} else {
		LogInfo("ASL *70: registered, no active node");
	}
}

void CIAXNetwork::logExtendedStatus()
{
	logLocalStatus();
	LogInfo("ASL *73: last connected node: %s; last mode: %s; connection attempts: %u; retry in: %u s",
		m_lastConnectedNode.empty() ? "none" : m_lastConnectedNode.c_str(),
		m_lastConnectedMonitor ? "monitor" : "transceive",
		m_connectionAttempts, m_retryTimer.getRemaining());
}

void CIAXNetwork::reportStatus(const char* reason)
{
	const char* link = "disconnected";
	if (m_status == IAXS_CONNECTING)
		link = "connecting";
	else if (m_status == IAXS_CONNECTED)
		link = "connected";
	else if (m_status == IAXS_REGISTERED)
		link = "waiting";

	nlohmann::json json;
	json["registration"] = m_registered ? "registered" : "registering";
	json["connection"] = link;
	json["source_id"] = m_sourceId;
	json["destination_id"] = m_destinationId;
	json["attempts"] = m_connectionAttempts;
	json["retry_in_seconds"] = m_retryTimer.getRemaining();
	json["reason"] = reason;
	WriteIAXStatus(json);
	WriteIAXEvent(json);
}

bool CIAXNetwork::retryRegistration()
{
	if (m_authAddrLen == 0U && CUDPSocket::lookupDualStack(m_authAddress, m_authPort, m_authAddr, m_authAddrLen) != 0)
		return false;
	if (!writeRegReq())
		return false;
	m_status = IAXS_REGISTERING;
	m_retryTimer.start(5U);
	return true;
}

void CIAXNetwork::scheduleRegistrationRefresh(unsigned int seconds)
{
	// The peer's REGACK refresh value is an expiry, not a suggested idle wait.
	// Renew at 75% of the lifetime, keeping at least a few seconds of margin.
	if (seconds == 0U)
		seconds = 60U;
	unsigned int delay = (seconds * 3U) / 4U;
	if (delay == 0U)
		delay = 1U;
	m_regRefreshTimer.setTimeout(delay);
	m_regRefreshTimer.start();
	m_refreshElapsedMs = 0U;
	LogInfo("IAX registration renewal scheduled in %u seconds (peer lifetime %u seconds)", delay, seconds);
}

bool CIAXNetwork::sendRenewalRequest()
{
	// The original implementation shares sequence counters and CALLTOKEN
	// storage between the registration and media legs. Temporarily substitute
	// the independent registration values, then restore the media leg intact.
	const unsigned char savedIn = m_iSeqNo;
	const unsigned char savedOut = m_oSeqNo;
	const std::string savedToken = m_callToken;
	m_iSeqNo = m_regISeqNo;
	m_oSeqNo = m_regOSeqNo;
	m_callToken.clear();
	const bool ok = writeRegReq();
	m_regISeqNo = m_iSeqNo;
	m_regOSeqNo = m_oSeqNo;
	m_iSeqNo = savedIn;
	m_oSeqNo = savedOut;
	m_callToken = savedToken;
	return ok;
}

bool CIAXNetwork::ackRenewal(const sockaddr_storage& addr, unsigned int addrLen, unsigned int ts)
{
	const IAX_STATUS savedStatus = m_status;
	const unsigned char savedIn = m_iSeqNo;
	const unsigned char savedOut = m_oSeqNo;
	m_status = IAXS_REGISTERING;
	m_iSeqNo = m_regISeqNo;
	m_oSeqNo = m_regOSeqNo;
	const bool ok = writeAck(addr, addrLen, ts);
	m_status = savedStatus;
	m_iSeqNo = savedIn;
	m_oSeqNo = savedOut;
	return ok;
}

bool CIAXNetwork::renewRegistration()
{
	if (m_authAddrLen == 0U)
		return false;
	if (!m_regRenewing) {
		std::uniform_int_distribution<uint16_t> dist(0x0001U, 0x7FFFU);
		m_sAuthCallNo = dist(m_random);
		m_dAuthCallNo = 0U;
		m_seed.clear();
		m_regISeqNo = 0U;
		m_regOSeqNo = 0U;
		m_regRenewing = true;
	}
	LogInfo("IAX registration renewal REGREQ sent for node %s", m_sourceId.c_str());
	return sendRenewalRequest();
}

bool CIAXNetwork::retryConnection()
{
	if (!lookupHost()) {
		LogWarning("IAX destination %s is not available in DNS; retrying", m_destinationId.c_str());
		reportStatus("dns_unavailable");
		return false;
	}

	std::uniform_int_distribution<uint16_t> dist(0x0001U, 0x7FFFU);
	m_sLinkCallNo = dist(m_random);
	m_dLinkCallNo = 0U;
	m_callToken.clear();
	m_keyed = false;
	m_txActive = false;
	m_newKey1 = false;
	m_buffer.clear();
	m_linkSilenceMs = 0U;
	if (!writeNew())
		return false;
	m_connectionAttempts++;
	m_status = IAXS_CONNECTING;
	m_retryTimer.start(5U);
	reportStatus("connection_attempt");
	return true;
}

bool CIAXNetwork::open()
{
	bool ret = true;
	if (!m_hostFile1.empty()) {
		ret = loadHostsFile(m_hostFile1);
		if (!ret)
			return false;
	}

	if (!m_hostFile2.empty()) {
		ret = loadHostsFile(m_hostFile2);
		if (!ret)
			return false;
	}

	LogMessage("Opening FM IAX network connection");

#if defined(_WIN32) || defined(_WIN64)
	if (!::CryptAcquireContext(&m_provider, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
		printf("CryptAcquireContext failed: %ld\n", ::GetLastError());
		return false;
	}
#endif

	ret = m_socket.openDualStack();
	if (!ret)
		return false;

#if defined(_WIN32) || defined(_WIN64)
	// The default Windows timer tick is ~15.6 ms, which makes the main loop
	// (and so the audio sent to IAX) arrive in 15/16/31 ms lumps with periodic
	// two-frame bursts.  1 ms resolution lets it run at its intended rate.
	if (!m_timerPeriodSet && ::timeBeginPeriod(1U) == TIMERR_NOERROR)
		m_timerPeriodSet = true;
#endif

	m_dAuthCallNo = 0U;
	m_dLinkCallNo = 0U;
	m_rxFrames = 0U;
	m_keyed = false;
	m_txActive = false;
	m_newKey1 = false;

	std::uniform_int_distribution<uint16_t> dist(0x0001U, 0x7FFFU);
	m_sAuthCallNo = dist(m_random);
	m_sLinkCallNo = dist(m_random);

	m_status = IAXS_REGISTERING;
	m_registered = false;
	m_regRenewing = false;
	m_regRefreshTimer.stop();
	m_refreshElapsedMs = 0U;
	m_maxLoopIntervalMs = 0U;
	m_slowLoopIntervals = 0U;
	m_connectionAttempts = 0U;
	m_connectRequested = m_autoConnect && !m_destinationId.empty();
	if (!retryRegistration()) {
		LogWarning("IAX registration could not start; will retry in 15 seconds");
		m_retryTimer.start(15U);
	}
	reportStatus("startup");

	return true;
}

bool CIAXNetwork::writeStart(const std::string& callsign)
{
	(void)callsign;
	if (m_status != IAXS_CONNECTED)
		return false;

	if (!m_enabled)
		return false;

	// Compatibility with the older INetwork interface.  Current mainline
	// FM handling starts a network talkspurt from the first real audio data,
	// not from the modem status/header indication.  The actual IAX start
	// signalling is therefore performed by writeData().
	return true;
}

bool CIAXNetwork::writeData(const float* data, unsigned int nSamples)
{
	assert(data != NULL);
	assert(nSamples > 0U);

	if (m_status != IAXS_CONNECTED)
		return false;

	if (!m_enabled)
		return false;
	if (m_monitor)
		return true;

	if (nSamples > 300U)
		return false;
	short audio[300U];
	for (unsigned int i = 0U; i < nSamples; i++)
		audio[i] = short(data[i] * 32767.0F + 0.5F);

	// Match current mainline FM behavior: the first real RF audio starts the
	// network transmission.  For IAX, use that same first audio block as the
	// required full voice frame instead of sending a fabricated silent frame.
	if (!m_txActive) {
		// Preserve the existing NEWKEY1 behavior while the exact AllStar keying
		// contract is being confirmed: older peers receive explicit RADIO_KEY,
		// while NEWKEY1 peers start from the full voice frame itself.
		if (!m_newKey1) {
			bool ret = writeKey(true);
			if (!ret)
				return false;
		}

		unsigned int ts = m_timestamp.elapsed();
		bool ret = writeAudio(audio, nSamples, ts);
		if (ret)
			m_txActive = true;

		m_txVoiceTs = ts;
		m_txVoiceMs = nSamples / 8U;
		m_txFullTs = ts;

		return ret;
	}

	unsigned int ts = nextVoiceTimestamp();

	m_txVoiceTs = ts;
	m_txVoiceMs = nSamples / 8U;

	// A mini frame carries only the low 16 bits of the timestamp, so when the
	// upper 16 bits change a full voice frame must be sent instead (RFC 5456
	// section 8.1.1, and what chan_iax2 does).
	if ((ts & 0xFFFF0000U) != (m_txFullTs & 0xFFFF0000U)) {
		m_txFullTs = ts;
		return writeAudio(audio, nSamples, ts);
	}

	return writeMiniFrame(audio, nSamples, ts);
}

unsigned int CIAXNetwork::nextVoiceTimestamp()
{
	unsigned int predicted = m_txVoiceTs + m_txVoiceMs;
	unsigned int now = m_timestamp.elapsed();

	// Late by more than the skew: there was a real hole in the audio, so
	// follow the clock.  Otherwise (including sending early, as in a burst
	// after a late wake-up) the frame follows on exactly from the last one.
	if (int(now - predicted) > int(MAX_TIMESTAMP_SKEW))
		return now;

	return predicted;
}

bool CIAXNetwork::writeEnd()
{
	if (m_status != IAXS_CONNECTED)
		return false;

	if (!m_enabled)
		return false;

	// A modem EOT without any RF audio must not generate an unsolicited IAX
	// unkey.  This mirrors the mainline concept that there is no network
	// transmission until writeData() has actually started one.
	if (!m_txActive)
		return true;

	bool ret = writeKey(false);
	m_txActive = false;

	return ret;
}

void CIAXNetwork::clock(unsigned int ms)
{
	// The caller passes actual elapsed time from FMGateway's stopwatch.
	// Record unusually long intervals without adding per-frame log noise.
	if (ms > m_maxLoopIntervalMs)
		m_maxLoopIntervalMs = ms;
	if (ms > 100U)
		++m_slowLoopIntervals;
	if (m_regRefreshTimer.isRunning())
		m_refreshElapsedMs += ms;
	m_regRefreshTimer.clock(ms);
	if (m_regRefreshTimer.isRunning() && m_regRefreshTimer.hasExpired()) {
		const unsigned int targetMs = m_regRefreshTimer.getTimeout() * 1000U;
		const unsigned int lateMs = m_refreshElapsedMs > targetMs ? m_refreshElapsedMs - targetMs : 0U;
		LogInfo("IAX renewal timing: late_ms=%u max_loop_ms=%u loops_over_100ms=%u",
			lateMs, m_maxLoopIntervalMs, m_slowLoopIntervals);
		if (!renewRegistration())
			LogWarning("IAX registration renewal request failed; retrying in 5 seconds");
		// Both missing replies and local send failures are retried, without
		// touching the separate media-call timer or state.
		m_regRefreshTimer.setTimeout(5U);
		m_regRefreshTimer.start();
		m_refreshElapsedMs = 0U;
	}
	// Explicit remote HANGUP cancels m_connectRequested, but a silent network
	// failure may not provide a HANGUP at all. Detect that separately.
	if (m_status == IAXS_CONNECTED) {
		const unsigned int LIMIT_MS = 90000U;
		if (ms >= LIMIT_MS - m_linkSilenceMs) {
			LogWarning("IAX node %s watchdog: last_peer_packet_ms=%u max_loop_ms=%u loops_over_100ms=%u; retrying active call",
				m_destinationId.c_str(), m_linkSilenceMs + ms,
				m_maxLoopIntervalMs, m_slowLoopIntervals);
			m_linkSilenceMs = 0U;
			m_status = IAXS_REGISTERED;
			m_keyed = false;
			m_txActive = false;
			m_newKey1 = false;
			m_buffer.clear();
			m_pingTimer.stop();
			m_retryTimer.start(15U);
			reportStatus("link_watchdog_timeout");
		} else {
			m_linkSilenceMs += ms;
		}
	}
	m_retryTimer.clock(ms);
	if (m_retryTimer.isRunning() && m_retryTimer.hasExpired()) {
		switch (m_status) {
		case IAXS_REGISTERING:
			if (!retryRegistration())
				m_retryTimer.start(15U);
			break;
		case IAXS_CONNECTING:
			if (++m_connectionAttempts % 6U == 0U) {
				LogWarning("IAX destination %s has not accepted the connection (%u attempts)", m_destinationId.c_str(), m_connectionAttempts);
				if (lookupHost())
					writeNew();
				reportStatus("waiting_for_destination");
			} else {
				writeNew();
			}
			// Back off on an unreachable peer; do not hammer a down ASL node.
			m_retryTimer.start(m_connectionAttempts >= 18U ? 60U :
				(m_connectionAttempts >= 6U ? 15U : 5U));
			break;
		case IAXS_REGISTERED:
			if (m_connectRequested) {
				if (!retryConnection())
					m_retryTimer.start(15U);
			} else {
				m_retryTimer.stop();
			}
			break;
		case IAXS_DISCONNECTED:
			m_status = IAXS_REGISTERING;
			if (!retryRegistration())
				m_retryTimer.start(30U);
			break;
		default:
			break;
		}

		if (!m_retryTimer.isRunning() &&
		    !(m_status == IAXS_REGISTERED && !m_connectRequested))
			m_retryTimer.start(5U);
	}

	m_pingTimer.clock(ms);
	if (m_pingTimer.isRunning() && m_pingTimer.hasExpired()) {
		writePing(m_serverAddr, m_serverAddrLen);
		m_pingTimer.start();
	}

	unsigned char buffer[BUFFER_LENGTH];

	sockaddr_storage addr;
	unsigned int addrLen;
	int length = m_socket.read(buffer, BUFFER_LENGTH, addr, addrLen);
	if (length <= 0)
		return;
	// Full frames require a 12-byte header; mini voice frames need 4.
	// Check before accessing timestamps, call numbers, frame types or IEs.
	const bool fullFrame = (buffer[0U] & 0x80U) != 0U;
	if (length < (fullFrame ? 12 : 4)) {
		LogWarning("Ignoring short IAX packet (%d bytes)", length);
		return;
	}
	// Do not hex-dump incoming packets: they can contain authentication data.

	if (!CUDPSocket::match(addr, m_authAddr, IPMATCHTYPE::ADDRESS_AND_PORT) &&
		!CUDPSocket::match(addr, m_serverAddr, IPMATCHTYPE::ADDRESS_AND_PORT)) {
		LogMessage("FM IAX packet received from an invalid source");
		return;
	}
	const bool registrationFrame = fullFrame &&
		(compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_REGAUTH) ||
		 compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_REGACK) ||
		 compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_REGREJ));
	if (registrationFrame) {
		const unsigned short localCallNo = ((buffer[2U] << 8) | buffer[3U]) & 0x7FFFU;
		if (!CUDPSocket::match(addr, m_authAddr, IPMATCHTYPE::ADDRESS_AND_PORT) ||
		    localCallNo != m_sAuthCallNo)
			return;
	}
	// A late HANGUP/voice/ACK from the previous node must not touch a
	// newly selected single call. Registration frames use a separate call.
	if (fullFrame && !registrationFrame &&
	    CUDPSocket::match(addr, m_serverAddr, IPMATCHTYPE::ADDRESS_AND_PORT) &&
	    m_registered && m_status != IAXS_REGISTERING) {
		const unsigned short localCallNo = ((buffer[2U] << 8) | buffer[3U]) & 0x7FFFU;
		if (localCallNo != m_sLinkCallNo) {
			if (m_debug) LogMessage("Ignoring IAX packet for obsolete local call %u", localCallNo);
			return;
		}
	}
	// Retire transmitted frames acknowledged by this peer, including ACKs
	// and VNAKs.  Registration uses separate sequence counters and cache.
	if (fullFrame && !registrationFrame && m_dLinkCallNo != 0U &&
	    CUDPSocket::match(addr, m_serverAddr, IPMATCHTYPE::ADDRESS_AND_PORT) &&
	    ((((static_cast<unsigned int>(buffer[0U]) << 8U) | buffer[1U]) & 0x7FFFU) == m_dLinkCallNo))
		acknowledgeLinkFrames(buffer[9U]);
	if (fullFrame && m_status == IAXS_CONNECTED &&
	    CUDPSocket::match(addr, m_serverAddr, IPMATCHTYPE::ADDRESS_AND_PORT))
		m_linkSilenceMs = 0U;

	if (CUDPSocket::match(addr, m_serverAddr, IPMATCHTYPE::ADDRESS_AND_PORT))
		logIAXHandshakeFrame(buffer, static_cast<unsigned int>(length), m_destinationId, m_monitor);

	// Mini frames only have a 4-byte header; never read their bytes 4..8.
	unsigned int ts = fullFrame ?
		((buffer[4U] << 24) | (buffer[5U] << 16) | (buffer[6U] << 8) | buffer[7U]) :
		((buffer[2U] << 8) | buffer[3U]);
	unsigned char iSeqNo = fullFrame ? buffer[8U] : 0U;
	// Full-frame OSeqNo must match our next expected inbound sequence.
	// Without this guard, delayed retransmitted UNKEY/VOICE/TEXT packets can
	// move m_iSeqNo backward and destabilize both audio and acknowledgments.
	if (fullFrame && !registrationFrame && m_status == IAXS_CONNECTED &&
	    m_dLinkCallNo != 0U &&
	    CUDPSocket::match(addr, m_serverAddr, IPMATCHTYPE::ADDRESS_AND_PORT) &&
	    ((((static_cast<unsigned int>(buffer[0U]) << 8U) | buffer[1U]) & 0x7FFFU) == m_dLinkCallNo) &&
	    !compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_ACK) &&
	    !compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_VNAK) &&
	    iSeqNo != m_iSeqNo) {
		const unsigned char forward = static_cast<unsigned char>(iSeqNo - m_iSeqNo);
		if (forward < 128U) {
			requestMissingLinkFrame();
		} else {
			// Duplicate/retransmission of an already processed frame.
			writeAck(addr, addrLen, ts);
		}
		return;
	}

	if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_ACK)) {
		unsigned short receivedDCallNo = ((buffer[2U] << 8) | buffer[3U]) & 0x7FFFU;
		unsigned short peerCallNo = ((buffer[0U] << 8) | buffer[1U]) & 0x7FFFU;

		if (m_status == IAXS_CONNECTING &&
			receivedDCallNo == m_sLinkCallNo &&
			CUDPSocket::match(addr, m_serverAddr, IPMATCHTYPE::ADDRESS_AND_PORT) &&
			peerCallNo != 0U && peerCallNo != m_dLinkCallNo) {
			LogMessage("IAX link peer call number learned from ACK: %u (was %u)",
				peerCallNo, m_dLinkCallNo);
			m_dLinkCallNo = peerCallNo;
		}
	}
	else if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_PING)) {
		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		writeAck(addr, addrLen, ts);
		writePong(addr, addrLen, ts);
	}
	else if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_PONG)) {
		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		writeAck(addr, addrLen, ts);
	}
	else if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_CALLTOKEN)) {
		if (m_status != IAXS_CONNECTING || !m_connectRequested)
			return;
		m_dLinkCallNo = 0U;

		m_callToken = getIEString(buffer, length, IAX_IE_CALLTOKEN);

		if (m_debug) LogMessage("IAX CALLTOKEN received (value redacted)");

		writeNew();
	}
	else if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_ACCEPT)) {
		// A late ACCEPT must not resurrect a *71-cancelled call.
		if (m_status != IAXS_CONNECTING || !m_connectRequested)
			return;
		unsigned short receivedDCallNo = ((buffer[2U] << 8) | buffer[3U]) & 0x7FFFU;
		unsigned short peerCallNo = ((buffer[0U] << 8) | buffer[1U]) & 0x7FFFU;

		if (m_status == IAXS_CONNECTING &&
			receivedDCallNo == m_sLinkCallNo &&
			CUDPSocket::match(addr, m_serverAddr, IPMATCHTYPE::ADDRESS_AND_PORT) &&
			peerCallNo != 0U && peerCallNo != m_dLinkCallNo) {
			LogMessage("IAX link peer call number learned from ACCEPT: %u (was %u)",
				peerCallNo, m_dLinkCallNo);
			m_dLinkCallNo = peerCallNo;
		}

		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		LogMessage("IAX ACCEPT received");

		writeAck(addr, addrLen, ts);

		m_status = IAXS_CONNECTED;
		m_registered = true;
		m_linkSilenceMs = 0U;
		m_lastConnectedNode = m_destinationId;
		m_lastConnectedMonitor = m_monitor;
		m_retryTimer.stop();
		m_pingTimer.start();
		reportStatus("connection_accepted");
	}
	else if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_REGREJ)) {
		if (m_status != IAXS_REGISTERING && !m_regRenewing)
			return;
		if (m_regRenewing) {
			LogWarning("IAX registration renewal rejected for node %s; retrying", m_sourceId.c_str());
			m_regISeqNo = iSeqNo + 1U;
			ackRenewal(addr, addrLen, ts);
			m_regRenewing = false;
			m_regRefreshTimer.setTimeout(15U);
			m_regRefreshTimer.start();
			return;
		}
		LogError("Registraton rejected by the IAX gateway");

		m_iSeqNo = iSeqNo + 1U;

		writeAck(addr, addrLen, ts);

		m_status = IAXS_DISCONNECTED;
		m_registered = false;
		m_regRefreshTimer.stop();
		m_authAddrLen = 0U;
		m_dAuthCallNo = 0U;
		m_seed.clear();
		m_keyed = false;
		m_txActive = false;
		m_newKey1 = false;

		m_retryTimer.start(120U);
		m_pingTimer.stop();
		reportStatus("registration_rejected");
	}
	else if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_REJECT)) {
		if (m_status != IAXS_CONNECTING || !m_connectRequested)
			return;
		logRemoteIAXCause(buffer, length, "REJECT", m_destinationId, m_monitor);
		LogWarning("IAX connection rejected by the gateway; retry scheduled");

		m_iSeqNo = iSeqNo + 1U;

		writeAck(addr, addrLen, ts);

		m_status = IAXS_REGISTERED;
		m_connectRequested = true;
		m_keyed = false;
		m_txActive = false;
		m_newKey1 = false;

		m_retryTimer.start(15U);
		m_pingTimer.stop();
		reportStatus("connection_rejected");
	}
	else if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_REGAUTH)) {
		if (m_status != IAXS_REGISTERING && !m_regRenewing)
			return;
		m_dAuthCallNo = ((buffer[0U] << 8) | (buffer[1U] << 0)) & 0x7FFFU;
		if (m_regRenewing) {
			const uint16_t method = getIEUInt16(buffer, length, IAX_IE_AUTHMETHODS);
			if ((method & IAX_AUTH_MD5) == 0U) {
				LogWarning("IAX registration renewal requires unsupported authentication 0x%X", static_cast<unsigned int>(method));
				m_regRenewing = false;
				m_regRefreshTimer.setTimeout(15U);
				m_regRefreshTimer.start();
			} else {
				m_seed = getIEString(buffer, length, IAX_IE_CHALLENGE);
				m_regISeqNo = iSeqNo + 1U;
				if (!sendRenewalRequest())
					LogWarning("IAX registration renewal authenticated REGREQ send failed");
			}
			return;
		}

		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		uint16_t method = getIEUInt16(buffer, length, IAX_IE_AUTHMETHODS);
		if ((method & IAX_AUTH_MD5) == 0x00U) {
			LogError("IAX Gateway wanted something other than MD5 authentication = 0x%02X", method);
			m_status = IAXS_DISCONNECTED;
			m_registered = false;
			m_keyed = false;
			m_txActive = false;
			m_newKey1 = false;
			m_retryTimer.start(120U);
			m_pingTimer.stop();
			reportStatus("unsupported_authentication");
		}
		else {
			m_seed = getIEString(buffer, length, IAX_IE_CHALLENGE);

			m_status = IAXS_REGISTERING;
			m_iSeqNo = iSeqNo + 1U;

			m_retryTimer.start();
			m_pingTimer.stop();
			writeRegReq();
		}
	}
	else if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_REGACK)) {
		if (m_status != IAXS_REGISTERING && !m_regRenewing)
			return;
		unsigned int grantedSeconds = getIEUInt16(buffer, length, IAX_IE_REFRESH);
		if (grantedSeconds == 0U)
			grantedSeconds = 60U;
		if (m_regRenewing) {
			m_regISeqNo = iSeqNo + 1U;
			ackRenewal(addr, addrLen, ts);
			m_regRenewing = false;
			m_registered = true;
			scheduleRegistrationRefresh(grantedSeconds);
			LogInfo("IAX registration renewed successfully for node %s", m_sourceId.c_str());
			m_maxLoopIntervalMs = 0U;
			m_slowLoopIntervals = 0U;
			return;
		}
		LogInfo("Registration accepted by the IAX gateway");

		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		writeAck(addr, addrLen, ts);

		m_status = IAXS_REGISTERED;
		m_registered = true;
		scheduleRegistrationRefresh(grantedSeconds);
		m_connectionAttempts = 0U;
		reportStatus("registration_accepted");
		m_retryTimer.stop();
		if (m_connectRequested) {
			if (!retryConnection())
				m_retryTimer.start(15U);
		} else {
			LogInfo("IAX registered; AutoConnect disabled, waiting for RF DTMF");
		}
		m_pingTimer.stop();
	}
	else if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_HANGUP)) {
		if (m_status != IAXS_CONNECTED && m_status != IAXS_CONNECTING)
			return;
		logRemoteIAXCause(buffer, length, "HANGUP", m_destinationId, m_monitor);
		LogInfo("IAX remote hangup; staying registered without reconnecting");
		m_iSeqNo = iSeqNo + 1U;

		writeAck(addr, addrLen, ts);

		m_status = IAXS_REGISTERED;
		m_connectRequested = false;
		m_linkSilenceMs = 0U;
		m_keyed = false;
		m_txActive = false;
		m_newKey1 = false;
		m_buffer.clear();

		// A normal remote hangup ends this call.  In particular, do not
		// repeatedly call an AllStar parrot node after it has finished.
		// Leave registration intact; only a new local DTMF command may dial.
		m_retryTimer.stop();
		m_pingTimer.stop();
		reportStatus("remote_hangup");
	}
	else if (compareFrame(buffer, AST_FRAME_CONTROL, AST_CONTROL_ANSWER)) {
		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		LogMessage("IAX ANSWER received");

		writeAck(addr, addrLen, ts);
	}
	else if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_VNAK)) {
		// VNAK requests retransmission; it neither advances incoming sequence
		// state nor requires a normal ACK.  The peer's ISeqNo is the first
		// outbound sequence it still expects.
		if (m_status == IAXS_CONNECTED &&
		    (((static_cast<unsigned int>(buffer[0U]) << 8U) | buffer[1U]) & 0x7FFFU) == m_dLinkCallNo)
			retransmitFromVnak(buffer[9U]);
		return;
	}
	else if (compareFrame(buffer, AST_FRAME_TEXT, 0U)) {
		m_iSeqNo = iSeqNo + 1U;

		unsigned int textLength = length - 12U;
		if (textLength > 0U && buffer[length - 1U] == 0x00U)
			textLength--;

		std::string text((char*)(buffer + 12U), textLength);

		if (m_debug) LogMessage("IAX TEXT received - %s", text.c_str());

		writeAck(addr, addrLen, ts);

		if (text == "!NEWKEY1!") {
			LogMessage("IAX NEWKEY1 received, replying");

			if (writeText("!NEWKEY1!")) {
				m_newKey1 = true;
				LogMessage("IAX NEWKEY1 handshake complete (voice-key mode)");
			}
		}
		else if (text == "!NEWKEY!") {
			LogMessage("IAX NEWKEY received, replying");

			if (writeText("!NEWKEY!")) {
				m_newKey1 = false;
				LogMessage("IAX NEWKEY handshake complete (explicit KEY compatible mode)");
			}
		}
		else if (text == "!IAXKEY!") {
			LogMessage("IAX IAXKEY received, replying");
			writeText("!IAXKEY! 1 1 0 0");
		}
	}
	else if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_LAGRQ)) {
		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		writeLagRq(addr, addrLen);
		writeLagRp(addr, addrLen, ts);
	}
	else if (compareFrame(buffer, AST_FRAME_IAX, IAX_COMMAND_LAGRP)) {
		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		writeAck(addr, addrLen, ts);
	}
	else if (compareFrame(buffer, AST_FRAME_CONTROL, AST_CONTROL_STOP_SOUNDS)) {
		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		LogMessage("IAX STOP_SOUNDS received");

		writeAck(addr, addrLen, ts);
	}
	else if (compareFrame(buffer, AST_FRAME_CONTROL, AST_CONTROL_KEY)) {
		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		LogMessage("IAX RADIO KEY received");

		writeAck(addr, addrLen, ts);
		m_keyed = true;
	}
	else if (compareFrame(buffer, AST_FRAME_CONTROL, AST_CONTROL_UNKEY)) {
		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		LogMessage("IAX RADIO UNKEY received");

		writeAck(addr, addrLen, ts);

		m_keyed = false;
	}
	else if (compareFrame(buffer, AST_FRAME_CNG, 0U)) {
		// Comfort Noise is a standard full frame, not voice audio.  A peer
		// may retransmit one with the R bit set in the destination call number.
		// ACK duplicates, but never move our expected incoming sequence back.
		if (buffer[8U] == m_iSeqNo)
			++m_iSeqNo;
		writeAck(addr, addrLen, ts);
		// Do not enqueue CNG as PCM or key RF.  The existing unkey/key
		// transitions remain the only transmit-audio state changes here.
	}
	else if (compareFrame(buffer, AST_FRAME_VOICE, AST_FORMAT_ULAW)) {
		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		writeAck(addr, addrLen, ts);

		if (!m_enabled)
			return;

		// AllStar peers do not consistently send AST_CONTROL_RADIO_KEY.
		// A full voice frame is therefore also a valid talkspurt start.
		if (!m_keyed) {
			LogMessage("IAX implicit RADIO KEY from full voice frame");
			m_keyed = true;
		}

		m_buffer.addData(buffer + 12U, length - 12U);
	}
	else if ((buffer[0U] & 0x80U) == 0x00U) {
		if (m_status != IAXS_CONNECTED)
			return;
		// Mini frames contain only the peer source call number, timestamp,
		// and audio.  Require the established link peer before allowing a
		// mini frame to key the RF side.
		unsigned short peerCallNo = ((buffer[0U] << 8) | buffer[1U]) & 0x7FFFU;

		if (!CUDPSocket::match(addr, m_serverAddr, IPMATCHTYPE::ADDRESS_AND_PORT) ||
			peerCallNo != m_dLinkCallNo) {
			LogMessage("FM IAX mini frame received from an invalid link source");
			return;
		}
		m_linkSilenceMs = 0U;

		if (!m_enabled)
			return;

		// Some AllStar talkspurts begin directly with mini voice frames,
		// including after an explicit RADIO_UNKEY.  Treat the first valid
		// mini voice frame as an implicit key in that case.
		if (!m_keyed) {
			LogMessage("IAX implicit RADIO KEY from mini voice frame");
			m_keyed = true;
		}

		m_buffer.addData(buffer + 4U, length - 4U);
	}
	else {
		CUtils::dump(2U, "Unknown IAX message received", buffer, length);

		m_rxFrames++;
		m_iSeqNo = iSeqNo + 1U;

		writeAck(addr, addrLen, ts);
	}
}

unsigned int CIAXNetwork::readData(float* out, unsigned int nOut)
{
	assert(out != NULL);
	assert(nOut > 0U);

	unsigned int bytes = m_buffer.dataSize() / sizeof(unsigned char);
	if (bytes == 0U)
		return 0U;

	if (bytes < nOut)
		nOut = bytes;

	unsigned char buffer[1500U];
	m_buffer.getData(buffer, nOut * sizeof(unsigned char));

	short audio[1500U];
	uLawDecode(buffer, audio, nOut);

	for (unsigned int i = 0U; i < nOut; i++)
		out[i] = float(audio[i]) / 65536.0F;

	return nOut;
}

void CIAXNetwork::reset()
{
	m_buffer.clear();

	// Reset only the media/key state here.  NEWKEY/NEWKEY1 negotiation is
	// a property of the established IAX link and must survive FM enable/disable
	// transitions.
	m_keyed = false;
	m_txActive = false;
}

void CIAXNetwork::close()
{
	// A normal parrot remote HANGUP leaves us registered with no live call.
	// Do not send a second, stale HANGUP during process shutdown.
	if (m_status == IAXS_CONNECTED ||
	    (m_status == IAXS_CONNECTING && m_dLinkCallNo != 0U))
		writeHangup();

	m_socket.close();

	m_status = IAXS_DISCONNECTED;
	m_registered = false;
	m_connectRequested = false;
	m_linkSilenceMs = 0U;
	m_keyed = false;
	m_txActive = false;
	m_newKey1 = false;

	m_retryTimer.stop();
	m_regRefreshTimer.stop();
	m_regRenewing = false;
	m_pingTimer.stop();
	reportStatus("gateway_stopping");

#if defined(_WIN32) || defined(_WIN64)
	::CryptReleaseContext(m_provider, 0UL);
	m_provider = 0UL;

	if (m_timerPeriodSet) {
		::timeEndPeriod(1U);
		m_timerPeriodSet = false;
	}
#endif

	LogMessage("Closing FM IAX network connection");
}

void CIAXNetwork::enable(bool enabled)
{
	if (enabled && !m_enabled)
		reset();
	else if (!enabled && m_enabled)
		reset();

	m_enabled = enabled;
}

bool CIAXNetwork::sendLinkFull(const unsigned char* buffer, unsigned int length)
{
	if (length < 12U)
		return false;
	SentFullFrame record;
	record.sequence = buffer[8U];
	record.bytes.assign(buffer, buffer + length);
	// Retain only the most recent 128 full frames.  This also makes sequence
	// wraparound unambiguous for the next VNAK recovery window.
	if (m_sentFullFrames.size() >= 128U)
		m_sentFullFrames.pop_front();
	m_sentFullFrames.push_back(record);
	++m_oSeqNo;
	return m_socket.write(buffer, length, m_serverAddr, m_serverAddrLen);
}

void CIAXNetwork::acknowledgeLinkFrames(unsigned char nextExpected)
{
	// IAX acknowledgments are cumulative: nextExpected is the next OSeqNo
	// the peer needs.  Retire only a contiguous acknowledged prefix.  The
	// half-range check makes 255->0 wrap unambiguous within our 128-frame
	// history window.
	while (!m_sentFullFrames.empty()) {
		const unsigned char distance = static_cast<unsigned char>(
			nextExpected - m_sentFullFrames.front().sequence);
		if (distance == 0U || distance > 128U)
			break;
		m_sentFullFrames.pop_front();
	}
}

void CIAXNetwork::retransmitFromVnak(unsigned char requested)
{
	const unsigned int now = m_timestamp.elapsed();
	if (m_haveLastVnak && m_lastVnakSeq == requested &&
	    (now - m_lastVnakMs) < 1000U)
		return;
	m_haveLastVnak = true;
	m_lastVnakSeq = requested;
	m_lastVnakMs = now;

	unsigned int count = 0U;
	for (std::deque<SentFullFrame>::const_iterator it = m_sentFullFrames.begin();
	     it != m_sentFullFrames.end(); ++it) {
		// An ISeqNo denotes the next frame the peer expects.  Only resend
		// cached frames within the next half of the wrapping sequence space.
		if (static_cast<unsigned char>(it->sequence - requested) >= 128U)
			continue;
		std::vector<unsigned char> packet(it->bytes);
		packet[2U] |= 0x80U; // Retransmission flag in destination call number.
		packet[9U] = m_iSeqNo;
		if (m_socket.write(packet.data(), static_cast<unsigned int>(packet.size()), m_serverAddr, m_serverAddrLen))
			++count;
		if (count >= 64U)
			break; // Bound a single VNAK recovery burst.
	}
	LogWarning("IAX VNAK node %s requested_seq=%u next_tx_seq=%u cached=%u retransmitted=%u",
		m_destinationId.c_str(), static_cast<unsigned int>(requested), static_cast<unsigned int>(m_oSeqNo),
		static_cast<unsigned int>(m_sentFullFrames.size()), count);
}

void CIAXNetwork::requestMissingLinkFrame()
{
	const unsigned int now = m_timestamp.elapsed();
	if (m_haveSentVnak && m_lastSentVnakSeq == m_iSeqNo &&
	    (now - m_lastSentVnakMs) < 1000U)
		return;
	m_haveSentVnak = true;
	m_lastSentVnakSeq = m_iSeqNo;
	m_lastSentVnakMs = now;
	unsigned char packet[12U] = {};
	packet[0U] = ((m_sLinkCallNo | 0x8000U) >> 8U) & 0xFFU;
	packet[1U] = m_sLinkCallNo & 0xFFU;
	packet[2U] = (m_dLinkCallNo >> 8U) & 0xFFU;
	packet[3U] = m_dLinkCallNo & 0xFFU;
	packet[4U] = (now >> 24U) & 0xFFU;
	packet[5U] = (now >> 16U) & 0xFFU;
	packet[6U] = (now >> 8U) & 0xFFU;
	packet[7U] = now & 0xFFU;
	packet[8U] = m_oSeqNo;
	packet[9U] = m_iSeqNo;
	packet[10U] = AST_FRAME_IAX;
	packet[11U] = IAX_COMMAND_VNAK;
	LogWarning("IAX inbound sequence gap: requesting retransmission from seq=%u",
		static_cast<unsigned int>(m_iSeqNo));
	m_socket.write(packet, 12U, m_serverAddr, m_serverAddrLen);
}

bool CIAXNetwork::writeNew()
{
	if (m_sourceId.size() > 64U || m_destinationId.size() > 64U || m_callToken.size() > 255U) {
		LogError("IAX NEW fields exceed safe encoding limits");
		return false;
	}
	unsigned short sCall = m_sLinkCallNo | 0x8000U;

	m_timestamp.start();

	m_oSeqNo = m_iSeqNo = 0U;
	m_sentFullFrames.clear();
	m_haveLastVnak = false;
	m_haveSentVnak = false;

	unsigned int length = 0U;

	// Includes all fixed IEs, bounded IDs, and at most a 255-byte calltoken.
	unsigned char buffer[512U];

	buffer[length++] = (sCall >> 8) & 0xFFU;
	buffer[length++] = (sCall >> 0) & 0xFFU;

	buffer[length++] = 0x00U;
	buffer[length++] = 0x00U;

	buffer[length++] = 0x00U;
	buffer[length++] = 0x00U;
	buffer[length++] = 0x00U;
	buffer[length++] = 0x00U;

	buffer[length++] = 0U;

	buffer[length++] = 0U;

	buffer[length++] = AST_FRAME_IAX;

	buffer[length++] = IAX_COMMAND_NEW;

	unsigned int pos = 0U;
	setIEUInt16(buffer, pos, IAX_IE_VERSION, IAX_PROTO_VERSION);
	setIEString(buffer, pos, IAX_IE_CALLED_NUMBER, m_destinationId);
	setIEString(buffer, pos, IAX_IE_CODEC_PREFS, "DMLC");
	setIEString(buffer, pos, IAX_IE_CALLING_NUMBER, m_sourceId);
	setIEUInt8(buffer, pos, IAX_IE_CALLINGPRES, 0U);
	setIEUInt8(buffer, pos, IAX_IE_CALLINGTON, 0U);
	setIEUInt16(buffer, pos, IAX_IE_CALLINGTNS, 0U);
	setIEString(buffer, pos, IAX_IE_CALLING_NAME, "");
	setIEString(buffer, pos, IAX_IE_LANGUAGE, "en");
	setIEString(buffer, pos, IAX_IE_USERNAME, "radio");
	setIEUInt32(buffer, pos, IAX_IE_FORMAT, AST_FORMAT_ULAW);
	setIEUInt32(buffer, pos, IAX_IE_CAPABILITY, AST_FORMAT_ULAW);
	setIEUInt16(buffer, pos, IAX_IE_ADSICPE, 2U);

	unsigned int dt = iaxDateTime();
	setIEUInt32(buffer, pos, IAX_IE_DATETIME, dt);

	length = setIEString(buffer, pos, IAX_IE_CALLTOKEN, m_callToken);

	LogInfo("IAX trace TX NEW node=%s mode=%s calling_number=%s called_number=%s username=radio calling_name=(empty) version=%u format=0x%X capability=0x%X codec_prefs=DMLC calltoken=%s bytes=%u",
		m_destinationId.c_str(), m_monitor ? "monitor" : "transceive", m_sourceId.c_str(),
		m_destinationId.c_str(), static_cast<unsigned int>(IAX_PROTO_VERSION), static_cast<unsigned int>(AST_FORMAT_ULAW),
		static_cast<unsigned int>(AST_FORMAT_ULAW), m_callToken.empty() ? "absent" : "present(redacted)", length);

	return sendLinkFull(buffer, length);
}

bool CIAXNetwork::writeKey(bool key)
{
	unsigned short sCall = m_sLinkCallNo | 0x8000U;
	unsigned int   ts = m_timestamp.elapsed();

	// The unkey must not be stamped before the end of the last voice frame
	// (voice timestamps can run slightly ahead of the clock).
	if (!key && m_txActive && int(ts - (m_txVoiceTs + m_txVoiceMs)) < 0)
		ts = m_txVoiceTs + m_txVoiceMs;

	unsigned char buffer[15U];

	buffer[0U] = (sCall >> 8) & 0xFFU;
	buffer[1U] = (sCall >> 0) & 0xFFU;

	buffer[2U] = (m_dLinkCallNo >> 8) & 0xFFU;
	buffer[3U] = (m_dLinkCallNo >> 0) & 0xFFU;

	buffer[4U] = (ts >> 24) & 0xFFU;
	buffer[5U] = (ts >> 16) & 0xFFU;
	buffer[6U] = (ts >> 8) & 0xFFU;
	buffer[7U] = (ts >> 0) & 0xFFU;

	buffer[8U] = m_oSeqNo;

	buffer[9U] = m_iSeqNo;

	buffer[10U] = AST_FRAME_CONTROL;

	buffer[11U] = key ? AST_CONTROL_KEY : AST_CONTROL_UNKEY;

	if (m_debug)
		CUtils::dump(1U, "FM IAX Network Data Sent", buffer, 12U);

	return sendLinkFull(buffer, 12U);
}

bool CIAXNetwork::writePing(const sockaddr_storage& addr, unsigned int addrLen)
{
	assert(addrLen > 0U);

	unsigned short sCall = m_sLinkCallNo | 0x8000U;
	unsigned int   ts = m_timestamp.elapsed();

	unsigned char buffer[15U];

	buffer[0U] = (sCall >> 8) & 0xFFU;
	buffer[1U] = (sCall >> 0) & 0xFFU;

	buffer[2U] = (m_dLinkCallNo >> 8) & 0xFFU;
	buffer[3U] = (m_dLinkCallNo >> 0) & 0xFFU;

	buffer[4U] = (ts >> 24) & 0xFFU;
	buffer[5U] = (ts >> 16) & 0xFFU;
	buffer[6U] = (ts >> 8) & 0xFFU;
	buffer[7U] = (ts >> 0) & 0xFFU;

	buffer[8U] = m_oSeqNo;

	buffer[9U] = m_iSeqNo;

	buffer[10U] = AST_FRAME_IAX;

	buffer[11U] = IAX_COMMAND_PING;

	if (m_debug)
		CUtils::dump(1U, "FM IAX Network Data Sent", buffer, 12U);

	return sendLinkFull(buffer, 12U);
}

bool CIAXNetwork::writePong(const sockaddr_storage& addr, unsigned int addrLen, unsigned int ts)
{
	assert(addrLen > 0U);

	unsigned short sCall = m_sLinkCallNo | 0x8000U;

	unsigned char buffer[50U];

	buffer[0U] = (sCall >> 8) & 0xFFU;
	buffer[1U] = (sCall >> 0) & 0xFFU;

	buffer[2U] = (m_dLinkCallNo >> 8) & 0xFFU;
	buffer[3U] = (m_dLinkCallNo >> 0) & 0xFFU;

	buffer[4U] = (ts >> 24) & 0xFFU;
	buffer[5U] = (ts >> 16) & 0xFFU;
	buffer[6U] = (ts >> 8) & 0xFFU;
	buffer[7U] = (ts >> 0) & 0xFFU;

	buffer[8U] = m_oSeqNo;

	buffer[9U] = m_iSeqNo;

	buffer[10U] = AST_FRAME_IAX;

	buffer[11U] = IAX_COMMAND_PONG;

	unsigned int  loss = m_rxLoss & 0xFFFFFFU;
	unsigned char pctage = (m_rxLoss * 100U) / m_rxFrames;

	loss |= (pctage << 24);

	unsigned int pos = 0U;
	setIEUInt32(buffer, pos, IAX_IE_RR_JITTER, m_rxJitter);
	setIEUInt32(buffer, pos, IAX_IE_RR_LOSS, loss);
	setIEUInt32(buffer, pos, IAX_IE_RR_PKTS, m_rxFrames);
	setIEUInt16(buffer, pos, IAX_IE_RR_DELAY, m_rxDelay);
	setIEUInt32(buffer, pos, IAX_IE_RR_DROPPED, m_rxDropped);
	setIEUInt32(buffer, pos, IAX_IE_RR_OOO, m_rxOOO);

	if (m_debug)
		CUtils::dump(1U, "FM IAX Network Data Sent", buffer, 46U);

	return sendLinkFull(buffer, 46U);
}

bool CIAXNetwork::writeAck(const sockaddr_storage& addr, unsigned int addrLen, unsigned int ts)
{
	assert(addrLen > 0U);

	unsigned short sCallNo = 0U;
	unsigned short dCallNo = 0U;

	if (m_status == IAXS_REGISTERING) {
		sCallNo = m_sAuthCallNo | 0x8000U;
		dCallNo = m_dAuthCallNo;
	}
	else {
		sCallNo = m_sLinkCallNo | 0x8000U;
		dCallNo = m_dLinkCallNo;
	}

	unsigned char buffer[15U];

	buffer[0U] = (sCallNo >> 8) & 0xFFU;
	buffer[1U] = (sCallNo >> 0) & 0xFFU;

	buffer[2U] = (dCallNo >> 8) & 0xFFU;
	buffer[3U] = (dCallNo >> 0) & 0xFFU;

	buffer[4U] = (ts >> 24) & 0xFFU;
	buffer[5U] = (ts >> 16) & 0xFFU;
	buffer[6U] = (ts >> 8) & 0xFFU;
	buffer[7U] = (ts >> 0) & 0xFFU;

	buffer[8U] = m_oSeqNo;

	buffer[9U] = m_iSeqNo;

	buffer[10U] = AST_FRAME_IAX;

	buffer[11U] = IAX_COMMAND_ACK;

	if (m_debug)
		CUtils::dump(1U, "FM IAX Network Data Sent", buffer, 12U);

	return m_socket.write(buffer, 12U, addr, addrLen);
}

bool CIAXNetwork::writeLagRp(const sockaddr_storage& addr, unsigned int addrLen, unsigned int ts)
{
	assert(addrLen > 0U);

	unsigned short sCall = m_sLinkCallNo | 0x8000U;

	unsigned char buffer[15U];

	buffer[0U] = (sCall >> 8) & 0xFFU;
	buffer[1U] = (sCall >> 0) & 0xFFU;

	buffer[2U] = (m_dLinkCallNo >> 8) & 0xFFU;
	buffer[3U] = (m_dLinkCallNo >> 0) & 0xFFU;

	buffer[4U] = (ts >> 24) & 0xFFU;
	buffer[5U] = (ts >> 16) & 0xFFU;
	buffer[6U] = (ts >> 8) & 0xFFU;
	buffer[7U] = (ts >> 0) & 0xFFU;

	buffer[8U] = m_oSeqNo;

	buffer[9U] = m_iSeqNo;

	buffer[10U] = AST_FRAME_IAX;

	buffer[11U] = IAX_COMMAND_LAGRP;

	if (m_debug)
		CUtils::dump(1U, "FM IAX Network Data Sent", buffer, 12U);

	return sendLinkFull(buffer, 12U);
}

bool CIAXNetwork::writeLagRq(const sockaddr_storage& addr, unsigned int addrLen)
{
	assert(addrLen > 0U);

	unsigned short sCall = m_sLinkCallNo | 0x8000U;
	unsigned int   ts = m_timestamp.elapsed();

	unsigned char buffer[15U];

	buffer[0U] = (sCall >> 8) & 0xFFU;
	buffer[1U] = (sCall >> 0) & 0xFFU;

	buffer[2U] = (m_dLinkCallNo >> 8) & 0xFFU;
	buffer[3U] = (m_dLinkCallNo >> 0) & 0xFFU;

	buffer[4U] = (ts >> 24) & 0xFFU;
	buffer[5U] = (ts >> 16) & 0xFFU;
	buffer[6U] = (ts >> 8) & 0xFFU;
	buffer[7U] = (ts >> 0) & 0xFFU;

	buffer[8U] = m_oSeqNo;

	buffer[9U] = m_iSeqNo;

	buffer[10U] = AST_FRAME_IAX;

	buffer[11U] = IAX_COMMAND_LAGRQ;

	if (m_debug)
		CUtils::dump(1U, "FM IAX Network Data Sent", buffer, 12U);

	return sendLinkFull(buffer, 12U);
}

bool CIAXNetwork::writeText(const std::string& text)
{
	if (text.size() > 287U) {
		LogWarning("IAX TEXT too long (%u bytes); refusing to send", static_cast<unsigned int>(text.size()));
		return false;
	}
	unsigned short sCall = m_sLinkCallNo | 0x8000U;
	unsigned int ts = m_timestamp.elapsed();

	unsigned char buffer[300U];

	buffer[0U] = (sCall >> 8) & 0xFFU;
	buffer[1U] = (sCall >> 0) & 0xFFU;

	buffer[2U] = (m_dLinkCallNo >> 8) & 0xFFU;
	buffer[3U] = (m_dLinkCallNo >> 0) & 0xFFU;

	buffer[4U] = (ts >> 24) & 0xFFU;
	buffer[5U] = (ts >> 16) & 0xFFU;
	buffer[6U] = (ts >> 8) & 0xFFU;
	buffer[7U] = (ts >> 0) & 0xFFU;

	buffer[8U] = m_oSeqNo;
	buffer[9U] = m_iSeqNo;

	buffer[10U] = AST_FRAME_TEXT;
	buffer[11U] = 0U;

	unsigned int textLength = (unsigned int)text.size();

	::memcpy(buffer + 12U, text.c_str(), textLength);
	buffer[12U + textLength] = 0x00U;

	unsigned int length = 12U + textLength + 1U;

	if (m_debug)
		CUtils::dump(1U, "FM IAX Network Data Sent", buffer, length);

	return sendLinkFull(buffer, length);
}

bool CIAXNetwork::writeHangup()
{
	unsigned short sCall = m_sLinkCallNo | 0x8000U;
	unsigned int   ts = m_timestamp.elapsed();

	unsigned char buffer[50U];

	buffer[0U] = (sCall >> 8) & 0xFFU;
	buffer[1U] = (sCall >> 0) & 0xFFU;

	buffer[2U] = (m_dLinkCallNo >> 8) & 0xFFU;
	buffer[3U] = (m_dLinkCallNo >> 0) & 0xFFU;

	buffer[4U] = (ts >> 24) & 0xFFU;
	buffer[5U] = (ts >> 16) & 0xFFU;
	buffer[6U] = (ts >> 8) & 0xFFU;
	buffer[7U] = (ts >> 0) & 0xFFU;

	buffer[8U] = m_oSeqNo;

	buffer[9U] = m_iSeqNo;

	buffer[10U] = AST_FRAME_IAX;

	buffer[11U] = IAX_COMMAND_HANGUP;

	unsigned int pos = 0U;
	unsigned int length = setIEUInt8(buffer, pos, IAX_IE_CAUSE, 0x00U);

	if (m_debug)
		CUtils::dump(1U, "FM IAX Network Data Sent", buffer, length);

	return sendLinkFull(buffer, length);
}

void CIAXNetwork::uLawEncode(const short* audio, unsigned char* buffer, unsigned int length) const
{
	assert(audio != NULL);
	assert(buffer != NULL);

	const unsigned short MULAW_MAX = 0x1FFFU;
	const unsigned short MULAW_BIAS = 33U;

	for (unsigned int i = 0U; i < length; i++) {
		unsigned short mask = 0x1000U;
		unsigned char  sign;
		unsigned char position = 12U;
		unsigned short number;

		if (audio[i] < 0) {
			number = -audio[i];
			sign = 0x80U;
		}
		else {
			number = audio[i];
			sign = 0x00U;
		}

		number += MULAW_BIAS;
		if (number > MULAW_MAX)
			number = MULAW_MAX;

		for (; ((number & mask) != mask && position >= 5U); mask >>= 1, position--)
			;

		unsigned char lsb = (number >> (position - 4U)) & 0x0FU;
		buffer[i] = ~(sign | ((position - 5U) << 4) | lsb);
	}
}

void CIAXNetwork::uLawDecode(const unsigned char* buffer, short* audio, unsigned int length) const
{
	assert(buffer != NULL);
	assert(audio != NULL);

	const unsigned short MULAW_BIAS = 33U;

	for (unsigned int i = 0U; i < length; i++) {
		bool sign = true;

		unsigned char number = ~buffer[i];
		if (number & 0x80U) {
			number &= 0x7FU;
			sign = false;
		}

		unsigned char position = ((number & 0xF0U) >> 4) + 5U;
		short decoded = ((1 << position) | ((number & 0x0FU) << (position - 4U))
			| (1 << (position - 5U))) - MULAW_BIAS;

		audio[i] = sign ? decoded : -decoded;
	}
}

bool CIAXNetwork::writeRegReq()
{
	if (m_sourceId.size() > 64U || m_callToken.size() > 255U) {
		LogError("IAX REGREQ fields exceed safe encoding limits");
		return false;
	}
	const unsigned short REFRESH_TIME = 60U;

	unsigned short sCall = m_sAuthCallNo | 0x8000U;
	unsigned short dCall = m_dAuthCallNo;

	unsigned int ts = m_timestamp.elapsed();

	unsigned char buffer[512U];

	buffer[0U] = (sCall >> 8) & 0xFFU;
	buffer[1U] = (sCall >> 0) & 0xFFU;

	buffer[2U] = (dCall >> 8) & 0xFFU;
	buffer[3U] = (dCall >> 0) & 0xFFU;

	buffer[4U] = (ts >> 24) & 0xFFU;
	buffer[5U] = (ts >> 16) & 0xFFU;
	buffer[6U] = (ts >> 8) & 0xFFU;
	buffer[7U] = (ts >> 0) & 0xFFU;

	buffer[8U] = m_oSeqNo;

	buffer[9U] = m_iSeqNo;

	buffer[10U] = AST_FRAME_IAX;

	buffer[11U] = IAX_COMMAND_REGREQ;

	unsigned int pos = 0U;
	setIEString(buffer, pos, IAX_IE_USERNAME, m_sourceId);

	setIEUInt16(buffer, pos, IAX_IE_REFRESH, REFRESH_TIME);

	if (m_dAuthCallNo > 0U) {
		std::string password = m_seed + m_password;

#if defined(_WIN32) || defined(_WIN64)
		uint8_t hash[16U];

		HCRYPTHASH hHash = 0;
		if (!::CryptCreateHash(m_provider, CALG_MD5, 0, 0, &hHash)) {
			LogError("CryptCreateHash failed: %ld", ::GetLastError());
			return false;
		}

		if (!::CryptHashData(hHash, (BYTE*)password.c_str(), DWORD(password.size()), 0)) {
			LogError("CryptHashData failed: %ld", ::GetLastError());
			return false;
		}

		DWORD cbHash = 16U;
		if (!::CryptGetHashParam(hHash, HP_HASHVAL, hash, &cbHash, 0)) {
			LogError("CryptGetHashParam failed: %ld", ::GetLastError());
			return false;
		}

		::CryptDestroyHash(hHash);

		char text[33U];
		::sprintf(text, "%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x",
			hash[0U], hash[1U], hash[2U], hash[3U],
			hash[4U], hash[5U], hash[6U], hash[7U],
			hash[8U], hash[9U], hash[10U], hash[11U],
			hash[12U], hash[13U], hash[14U], hash[15U]);

		setIEString(buffer, pos, IAX_IE_MD5_RESULT, text, 32U);
#else
		char hash[MD5_DIGEST_STRING_LENGTH];

		::MD5Data((uint8_t*)password.c_str(), password.size(), hash);

		setIEString(buffer, pos, IAX_IE_MD5_RESULT, hash, MD5_DIGEST_STRING_LENGTH - 1U);
#endif
	}
	else {
		m_oSeqNo++;
	}

	unsigned int length = setIEString(buffer, pos, IAX_IE_CALLTOKEN, m_callToken);

	if (m_debug)
		CUtils::dump(1U, "FM IAX Network Data Sent", buffer, length);

	return m_socket.write(buffer, length, m_authAddr, m_authAddrLen);
}

bool CIAXNetwork::writeAudio(const short* audio, unsigned int length, unsigned int ts)
{
	assert(audio != NULL);
	assert(length > 0U);
	if (length > 288U)
		return false;

	unsigned short sCall = m_sLinkCallNo | 0x8000U;

	unsigned char buffer[300U];

	buffer[0U] = (sCall >> 8) & 0xFFU;
	buffer[1U] = (sCall >> 0) & 0xFFU;

	buffer[2U] = (m_dLinkCallNo >> 8) & 0xFFU;
	buffer[3U] = (m_dLinkCallNo >> 0) & 0xFFU;

	buffer[4U] = (ts >> 24) & 0xFFU;
	buffer[5U] = (ts >> 16) & 0xFFU;
	buffer[6U] = (ts >> 8) & 0xFFU;
	buffer[7U] = (ts >> 0) & 0xFFU;

	buffer[8U] = m_oSeqNo;

	buffer[9U] = m_iSeqNo;

	buffer[10U] = AST_FRAME_VOICE;

	buffer[11U] = AST_FORMAT_ULAW;

	uLawEncode(audio, buffer + 12U, length);

	if (m_debug)
		CUtils::dump(1U, "FM IAX Network Data Sent", buffer, 12U + length);

	return sendLinkFull(buffer, 12U + length);
}

bool CIAXNetwork::writeMiniFrame(const short* audio, unsigned int length, unsigned int ts)
{
	assert(audio != NULL);
	assert(length > 0U);
	if (length > 296U)
		return false;

	unsigned char buffer[300U];

	buffer[0U] = (m_sLinkCallNo >> 8) & 0xFFU;
	buffer[1U] = (m_sLinkCallNo >> 0) & 0xFFU;

	buffer[2U] = (ts >> 8) & 0xFFU;
	buffer[3U] = (ts >> 0) & 0xFFU;

	uLawEncode(audio, buffer + 4U, length);

	if (m_debug)
		CUtils::dump(1U, "FM IAX Network Data Sent", buffer, 4U + length);

	return m_socket.write(buffer, 4U + length, m_serverAddr, m_serverAddrLen);
}

bool CIAXNetwork::compareFrame(const unsigned char* buffer, unsigned char type1, unsigned char type2) const
{
	assert(buffer != NULL);

	if ((buffer[0U] & 0x80U) == 0x00U)
		return false;

	return (buffer[10U] == type1) && (buffer[11U] == type2);
}

unsigned int CIAXNetwork::iaxDateTime() const
{
	time_t now = ::time(NULL);

	struct tm* tm = ::gmtime(&now);

	unsigned int dt = 0U;
	dt |= (tm->tm_sec & 0x0000001FU) << 0;
	dt |= (tm->tm_min & 0x0000003FU) << 5;
	dt |= (tm->tm_hour & 0x0000001FU) << 11;

	dt |= (tm->tm_mday & 0x0000001FU) << 16;

	dt |= ((tm->tm_mon + 1) & 0x0000000FU) << 21;

	dt |= ((tm->tm_year - 100) & 0x0000007FU) << 25;

	return dt;
}

unsigned int CIAXNetwork::setIEString(unsigned char* buffer, unsigned int& pos, unsigned char ie, const std::string& text) const
{
	assert(buffer != NULL);

	const unsigned int length = 12U;

	buffer[length + pos] = ie;
	pos++;

	buffer[length + pos] = (unsigned char)text.size();
	pos++;

	for (const auto it : text) {
		buffer[length + pos] = it;
		pos++;
	}

	return length + pos;
}

unsigned int CIAXNetwork::setIEString(unsigned char* buffer, unsigned int& pos, unsigned char ie, const char* text, unsigned char size) const
{
	assert(buffer != NULL);
	assert(text != NULL);

	const unsigned int length = 12U;

	buffer[length + pos] = ie;
	pos++;

	buffer[length + pos] = size;
	pos++;

	for (unsigned char i = 0U; i < size; i++) {
		buffer[length + pos] = text[i];
		pos++;
	}

	return length + pos;
}

unsigned int CIAXNetwork::setIEUInt32(unsigned char* buffer, unsigned int& pos, unsigned char ie, uint32_t value) const
{
	assert(buffer != NULL);

	const unsigned int length = 12U;

	buffer[length + pos] = ie;
	pos++;

	buffer[length + pos] = (unsigned char)sizeof(uint32_t);
	pos++;

	buffer[length + pos] = (value >> 24) & 0xFFU;
	pos++;

	buffer[length + pos] = (value >> 16) & 0xFFU;
	pos++;

	buffer[length + pos] = (value >> 8) & 0xFFU;
	pos++;

	buffer[length + pos] = (value >> 0) & 0xFFU;
	pos++;

	return length + pos;
}

unsigned int CIAXNetwork::setIEUInt16(unsigned char* buffer, unsigned int& pos, unsigned char ie, uint16_t value) const
{
	assert(buffer != NULL);

	const unsigned int length = 12U;

	buffer[length + pos] = ie;
	pos++;

	buffer[length + pos] = (unsigned char)sizeof(uint16_t);
	pos++;

	buffer[length + pos] = (value >> 8) & 0xFFU;
	pos++;

	buffer[length + pos] = (value >> 0) & 0xFFU;
	pos++;

	return length + pos;
}

unsigned int CIAXNetwork::setIEUInt8(unsigned char* buffer, unsigned int& pos, unsigned char ie, uint8_t value) const
{
	assert(buffer != NULL);

	const unsigned int length = 12U;

	buffer[length + pos] = ie;
	pos++;

	buffer[length + pos] = (unsigned char)sizeof(uint8_t);
	pos++;

	buffer[length + pos] = value;
	pos++;

	return length + pos;
}

std::string CIAXNetwork::getIEString(const unsigned char* buffer, unsigned int length, unsigned char ie) const
{
	assert(buffer != NULL);
	assert(length > 0U);

	unsigned int pos = 12U;

	while (pos + 2U <= length) {
		const unsigned int len = buffer[pos + 1U];
		if (len > length - pos - 2U) break;
		if (buffer[pos] == ie) {
			return std::string((char*)(buffer + pos + 2U), len);
		}
		else {
			pos += len + 2U;
		}
	}

	return "";
}

uint32_t CIAXNetwork::getIEUInt32(const unsigned char* buffer, unsigned int length, unsigned char ie) const
{
	assert(buffer != NULL);
	assert(length > 0U);

	unsigned int pos = 12U;

	while (pos + 2U <= length) {
		const unsigned int len = buffer[pos + 1U];
		if (len > length - pos - 2U) break;
		if (buffer[pos] == ie) {
			if (len != sizeof(uint32_t))
				return 0U;

			uint32_t value = 0U;
			value |= buffer[pos + 2U] << 24U;
			value |= buffer[pos + 3U] << 16U;
			value |= buffer[pos + 4U] << 8U;
			value |= buffer[pos + 5U] << 0U;
			return value;
		}
		else {
			pos += len + 2U;
		}
	}

	return 0U;
}

uint16_t CIAXNetwork::getIEUInt16(const unsigned char* buffer, unsigned int length, unsigned char ie) const
{
	assert(buffer != NULL);
	assert(length > 0U);

	unsigned int pos = 12U;

	while (pos + 2U <= length) {
		const unsigned int len = buffer[pos + 1U];
		if (len > length - pos - 2U) break;
		if (buffer[pos] == ie) {
			if (len != sizeof(uint16_t))
				return 0U;

			uint16_t value = 0U;
			value |= buffer[pos + 2U] << 8U;
			value |= buffer[pos + 3U] << 0U;
			return value;
		}
		else {
			pos += len + 2U;
		}
	}

	return 0U;
}

uint8_t CIAXNetwork::getIEUInt8(const unsigned char* buffer, unsigned int length, unsigned char ie) const
{
	assert(buffer != NULL);
	assert(length > 0U);

	unsigned int pos = 12U;

	while (pos + 2U <= length) {
		const unsigned int len = buffer[pos + 1U];
		if (len > length - pos - 2U) break;
		if (buffer[pos] == ie) {
			if (len != sizeof(uint8_t))
				return 0U;

			return buffer[pos + 2U];
		}
		else {
			pos += len + 2U;
		}
	}

	return 0U;
}

std::string CIAXNetwork::getAddress()
{
	if (m_serverAddrLen == 0U)
		return "NONE";

	char buffer1[250U];
	char buffer2[250U];

	int ret = ::getnameinfo((sockaddr*)&m_serverAddr, m_serverAddrLen, buffer1, 250, buffer2, 250, NI_NUMERICHOST | NI_NUMERICSERV);
	if (ret != 0)
		return "NONE";

	return std::string(buffer1);
}

bool CIAXNetwork::loadHostsFile(const std::string& fileName)
{
	assert(!fileName.empty());

	FILE* fp = ::fopen(fileName.c_str(), "rt");
	if (fp == NULL) {
		LogError("Cannot open the IAX hosts file - %s", fileName.c_str());
		return false;
	}

	char buffer[BUFFER_LENGTH];
	unsigned int n = 0U;

	while (::fgets(buffer, BUFFER_LENGTH, fp) != NULL) {
		if ((buffer[0U] < '0') || (buffer[0U] > '9'))
			continue;

		char* p1 = ::strtok(buffer, "=");
		char* p2 = ::strtok(NULL, "@");
		char* p3 = ::strtok(NULL, ":");
		char* p4 = ::strtok(NULL, "/");
		char* p5 = ::strtok(NULL, ",");
		char* p6 = ::strtok(NULL, "\r\n");

		if ((p1 == NULL) || (p2 == NULL) || (p3 == NULL) || (p4 == NULL) || (p5 == NULL) || (p6 == NULL))
			continue;

		m_hosts[p1] = std::pair<std::string, unsigned short>(std::string(p3), (unsigned short)::atoi(p4));
		n++;
	}

	::fclose(fp);

	LogInfo("Loaded %u IAX hosts from %s, hosts list is %d entries long", n, fileName.c_str(), m_hosts.size());

	return true;
}

bool CIAXNetwork::lookupHost()
{
	assert(!m_destinationId.empty());

	const unsigned short DEFAULT_IAX_PORT = 4569U;

	std::string dnsName = m_destinationId + ".nodes.allstarlink.org";
	std::string srvName = "_iax._udp." + dnsName;

	LogMessage("Looking up IAX node %s using SRV name %s",
		m_destinationId.c_str(), srvName.c_str());

	std::vector<IAXSRVRecord> records;

	if (lookupIAXSRV(srvName, records)) {
		IAXSRVRecord selected = { 0U, 0U, 0U, "" };

		if (selectIAXSRV(records, m_random, selected)) {
			if (selected.target == ".") {
				LogError("IAX SRV record indicates node %s is unavailable",
					m_destinationId.c_str());
				return false;
			}

			LogMessage("IAX SRV node %s: target=%s port=%u priority=%u weight=%u",
				m_destinationId.c_str(),
				selected.target.c_str(),
				selected.port,
				selected.priority,
				selected.weight);

			if (CUDPSocket::lookupDualStack(
				selected.target,
				selected.port,
				m_serverAddr,
				m_serverAddrLen) == 0) {

				LogMessage("Mapped IAX node id of %s via SRV/DNS to %s:%u",
					m_destinationId.c_str(),
					getAddress().c_str(),
					selected.port);

				return true;
			}

			LogWarning("Cannot resolve IAX SRV target %s",
				selected.target.c_str());
		}
	}
	else {
		LogMessage("No usable IAX SRV record found for node %s",
			m_destinationId.c_str());
	}

	LogMessage("Trying direct DNS name %s using default IAX port %u",
		dnsName.c_str(), DEFAULT_IAX_PORT);

	if (CUDPSocket::lookupDualStack(
		dnsName,
		DEFAULT_IAX_PORT,
		m_serverAddr,
		m_serverAddrLen) == 0) {

		LogMessage("Mapped IAX node id of %s via DNS to %s:%u",
			m_destinationId.c_str(),
			getAddress().c_str(),
			DEFAULT_IAX_PORT);

		return true;
	}

	LogWarning("DNS lookup for IAX node %s failed, trying IAX hosts file",
		m_destinationId.c_str());

	const auto& lookup = m_hosts.find(m_destinationId);
	if (lookup == m_hosts.cend()) {
		LogError("Cannot find %s using SRV, DNS, or in the host list",
			m_destinationId.c_str());
		return false;
	}

	std::pair<std::string, unsigned short> entry = lookup->second;

	if (CUDPSocket::lookupDualStack(
		entry.first,
		entry.second,
		m_serverAddr,
		m_serverAddrLen) != 0) {

		LogError("Cannot resolve the hostname/address of %s:%u",
			entry.first.c_str(), entry.second);
		return false;
	}

	LogMessage("Mapped IAX node id of %s via hosts file to %s:%u",
		m_destinationId.c_str(),
		getAddress().c_str(),
		entry.second);

	return true;
}
