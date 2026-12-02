/*
 *   Copyright (C) 2022,2023,2025 by Jonathan Naylor G4KLX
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

#include <cassert>
#include <cstdio>
#include <cstring>

#if defined(_WIN32) || defined(_WIN64)
#include <process.h>
#else
#include <unistd.h>
#endif

CMQTTConnection::CMQTTConnection(const std::string& host, unsigned short port, const std::string& name, const bool authEnabled, const std::string& username, const std::string& password, const std::vector<std::pair<std::string, void (*)(const unsigned char*, unsigned int)>>& subs, unsigned int keepalive, MQTT_QOS qos) :
m_host(host),
m_port(port),
m_name(name),
m_authEnabled(authEnabled),
m_username(username),
m_password(password),
m_subs(subs),
m_keepalive(keepalive),
m_qos(qos),
m_mosq(nullptr),
m_connected(false)
{
	assert(!host.empty());
	assert(port > 0U);
	assert(!name.empty());
	assert(keepalive >= 5U);

	::mosquitto_lib_init();
}

CMQTTConnection::~CMQTTConnection()
{
	::mosquitto_lib_cleanup();
}

bool CMQTTConnection::open()
{
	char name[50U];
#if defined(_WIN32) || defined(_WIN64)
	::sprintf(name, "FMGateway.%u", (unsigned)::_getpid());
#else
	::sprintf(name, "FMGateway.%u", (unsigned)::getpid());
#endif

	::fprintf(stdout, "FMGateway (%s) connecting to MQTT as %s\n", m_name.c_str(), name);

	m_mosq = ::mosquitto_new(name, true, this);
	if (m_mosq == nullptr) {
		::fprintf(stderr, "MQTT Error newing: Out of memory.\n");
		return false;
	}

	if (m_authEnabled)
		::mosquitto_username_pw_set(m_mosq, m_username.c_str(), m_password.c_str());

	::mosquitto_connect_callback_set(m_mosq, onConnect);
	::mosquitto_subscribe_callback_set(m_mosq, onSubscribe);
	::mosquitto_message_callback_set(m_mosq, onMessage);
	::mosquitto_disconnect_callback_set(m_mosq, onDisconnect);
	::mosquitto_reconnect_delay_set(m_mosq, 2U, 30U, true);

	const std::string willTopic = m_name + "/iax/status";
	const char* offline = "{\"registration\":\"unknown\",\"connection\":\"offline\",\"reason\":\"gateway_unavailable\"}";
	::mosquitto_will_set(m_mosq, willTopic.c_str(), (int)::strlen(offline), offline, 1, true);

	// Use asynchronous connection to prevent the gateway from blocking if the broker is down
	int rc = ::mosquitto_connect_async(m_mosq, m_host.c_str(), m_port, m_keepalive);
	if (rc != MOSQ_ERR_SUCCESS) {
		// Do not destroy m_mosq and do not return false.
		// Mosquitto will try to reconnect in the background. Just warn the user.
		::fprintf(stderr, "MQTT Warning: Unable to connect immediately (will keep trying): %s\n", ::mosquitto_strerror(rc));
	}

	rc = ::mosquitto_loop_start(m_mosq);
	if (rc != MOSQ_ERR_SUCCESS) {
		::mosquitto_disconnect(m_mosq);
		::mosquitto_destroy(m_mosq);
		m_mosq = nullptr;
		::fprintf(stderr, "MQTT Error loop starting: %s\n", ::mosquitto_strerror(rc));
		return false;
	}

	return true;
}

void CMQTTConnection::updateIAXStatus(const std::string& json)
{
	{
		std::lock_guard<std::mutex> lock(m_statusMutex);
		m_lastIAXStatus = json;
	}

	if (m_connected) {
		const std::string topic = m_name + "/iax/status";
		::mosquitto_publish(m_mosq, nullptr, topic.c_str(), (int)json.size(), json.c_str(), 1, true);
	}
}

void CMQTTConnection::publishIAXEvent(const std::string& json)
{
	if (!m_connected)
		return;
	const std::string topic = m_name + "/iax/event";
	::mosquitto_publish(m_mosq, nullptr, topic.c_str(), (int)json.size(), json.c_str(), 1, false);
}

void CMQTTConnection::updateActivityStatus(const std::string& json)
{
	{
		std::lock_guard<std::mutex> lock(m_statusMutex);
		m_lastActivityStatus = json;
	}
	if (m_connected) {
		const std::string topic = m_name + "/activity/status";
		::mosquitto_publish(m_mosq, nullptr, topic.c_str(), (int)json.size(), json.c_str(), 1, true);
	}
}

void CMQTTConnection::publishActivityEvent(const std::string& json)
{
	if (!m_connected)
		return;
	const std::string topic = m_name + "/activity/event";
	::mosquitto_publish(m_mosq, nullptr, topic.c_str(), (int)json.size(), json.c_str(), 1, false);
}

bool CMQTTConnection::publish(const char* topic, const char* text)
{
	assert(topic != nullptr);
	assert(text != nullptr);

	return publish(topic, (unsigned char*)text, (unsigned int)::strlen(text));
}

bool CMQTTConnection::publish(const char* topic, const std::string& text)
{
	assert(topic != nullptr);

	return publish(topic, (unsigned char*)text.c_str(), (unsigned int)text.size());
}

bool CMQTTConnection::publish(const char* topic, const unsigned char* data, unsigned int len)
{
	assert(topic != nullptr);
	assert(data != nullptr);

	if (!m_connected)
		return false;

	if (::strchr(topic, '/') == nullptr) {
		char topicEx[100U];
		::sprintf(topicEx, "%s/%s", m_name.c_str(), topic);

		int rc = ::mosquitto_publish(m_mosq, nullptr, topicEx, len, data, static_cast<int>(m_qos), false);
		if (rc != MOSQ_ERR_SUCCESS) {
			::fprintf(stderr, "MQTT Error publishing: %s\n", ::mosquitto_strerror(rc));
			return false;
		}
	}
	else {
		int rc = ::mosquitto_publish(m_mosq, nullptr, topic, len, data, static_cast<int>(m_qos), false);
		if (rc != MOSQ_ERR_SUCCESS) {
			::fprintf(stderr, "MQTT Error publishing: %s\n", ::mosquitto_strerror(rc));
			return false;
		}
	}

	return true;
}

void CMQTTConnection::close()
{
	if (m_mosq != nullptr) {
		::mosquitto_disconnect(m_mosq);
		::mosquitto_loop_stop(m_mosq, true);
		::mosquitto_destroy(m_mosq);
		m_mosq = nullptr;
	}
}

void CMQTTConnection::onConnect(mosquitto* mosq, void* obj, int rc)
{
	assert(mosq != nullptr);
	assert(obj != nullptr);

	::fprintf(stdout, "MQTT: on_connect: %s\n", ::mosquitto_connack_string(rc));
	if (rc != 0) {
		::mosquitto_disconnect(mosq);
		return;
	}
	CMQTTConnection* connected = static_cast<CMQTTConnection*>(obj);
	{
		std::lock_guard<std::mutex> lock(connected->m_statusMutex);
		if (!connected->m_lastIAXStatus.empty()) {
			const std::string topic = connected->m_name + "/iax/status";
			::mosquitto_publish(mosq, nullptr, topic.c_str(), (int)connected->m_lastIAXStatus.size(), connected->m_lastIAXStatus.c_str(), 1, true);
		}
		if (!connected->m_lastActivityStatus.empty()) {
			const std::string topic = connected->m_name + "/activity/status";
			::mosquitto_publish(mosq, nullptr, topic.c_str(), (int)connected->m_lastActivityStatus.size(), connected->m_lastActivityStatus.c_str(), 1, true);
		}
	}

	CMQTTConnection* p = static_cast<CMQTTConnection*>(obj);
	p->m_connected = true;

	for (std::vector<std::pair<std::string, void (*)(const unsigned char*, unsigned int)>>::const_iterator it = p->m_subs.cbegin(); it != p->m_subs.cend(); ++it) {
		std::string topic = (*it).first;

		if (topic.find_first_of('/') == std::string::npos) {
			char topicEx[100U];
			::sprintf(topicEx, "%s/%s", p->m_name.c_str(), topic.c_str());

			rc = ::mosquitto_subscribe(mosq, nullptr, topicEx, static_cast<int>(p->m_qos));
			if (rc != MOSQ_ERR_SUCCESS) {
				::fprintf(stderr, "MQTT: error subscribing to %s - %s\n", topicEx, ::mosquitto_strerror(rc));
				::mosquitto_disconnect(mosq);
			}
		}
		else {
			rc = ::mosquitto_subscribe(mosq, nullptr, topic.c_str(), static_cast<int>(p->m_qos));
			if (rc != MOSQ_ERR_SUCCESS) {
				::fprintf(stderr, "MQTT: error subscribing to %s - %s\n", topic.c_str(), ::mosquitto_strerror(rc));
				::mosquitto_disconnect(mosq);
			}
		}
	}
}

void CMQTTConnection::onSubscribe(mosquitto* mosq, void* obj, int mid, int qosCount, const int* grantedQOS)
{
	assert(mosq != nullptr);
	assert(obj != nullptr);
	assert(grantedQOS != nullptr);

	for (int i = 0; i < qosCount; i++)
		::fprintf(stdout, "MQTT: on_subscribe: %d:%d\n", i, grantedQOS[i]);
}

void CMQTTConnection::onMessage(mosquitto* mosq, void* obj, const mosquitto_message* message)
{
	assert(mosq != nullptr);
	assert(obj != nullptr);
	assert(message != nullptr);

	CMQTTConnection* p = static_cast<CMQTTConnection*>(obj);

	for (std::vector<std::pair<std::string, void (*)(const unsigned char*, unsigned int)>>::const_iterator it = p->m_subs.cbegin(); it != p->m_subs.cend(); ++it) {
		std::string topic = (*it).first;

		char topicEx[100U];
		::sprintf(topicEx, "%s/%s", p->m_name.c_str(), topic.c_str());

		if (::strcmp(topicEx, message->topic) == 0) {
			(*it).second((unsigned char*)message->payload, message->payloadlen);
			break;
		}
	}
}

void CMQTTConnection::onDisconnect(mosquitto* mosq, void* obj, int rc)
{
	assert(mosq != nullptr);
	assert(obj != nullptr);

	::fprintf(stdout, "MQTT: on_disconnect: %s\n", ::mosquitto_reason_string(rc));

	CMQTTConnection* p = static_cast<CMQTTConnection*>(obj);
	p->m_connected = false;
}
