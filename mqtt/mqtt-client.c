#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netdb.h>

// MQTT Control Packet Types
#define MQTT_CONNECT 0x10
#define MQTT_CONNACK 0x20
#define MQTT_PUBLISH 0x30
#define MQTT_PINGREQ 0xC0
#define MQTT_PINGRESP 0xD0
#define MQTT_DISCONNECT 0xE0

#define MQTT_KEEP_ALIVE 60

// Send all bytes over TCP

int send_all(int sock, const uint8_t *buf, size_t len) {
    
    size_t total_sent = 0;

    while (total_sent < len) {

        ssize_t sent = send(
            sock,
            buf + total_sent,
            len - total_sent,
            0
        );

        if (sent < 0) {
            if (errno == EINTR)
                continue;

            perror("send failed");
            return -1;
        }

        if (sent == 0) 
            return -1;

        total_sent += sent;
    }

    return 0;
}

// Receive exact number of bytes

int recv_all(int sock, uint8_t *buf, size_t len) {

    size_t total_received = 0;

    while (total_received < len)
    {
        ssize_t received = recv(
            sock,
            buf + total_received,
            len - total_received,
            0
        );

        if (received < 0) {

            if (errno == EINTR)
                continue;

            perror("recv failed");
            return -1;
        }

        if (received == 0) {
            fprintf(stderr, "Connection closed by broker\n");
            return -1;
        }

        total_received += received;
    }

    return 0;
}

// Helper: Encode Remaining Length (up to 16, 383 bytes for simplicity)
int encode_remaining_length(uint8_t *buf, uint32_t len) {
    int i = 0;
    do {
        uint8_t byte = len % 128;
        len /= 128;
        if (len > 0) byte |= 0x80;
        buf[i++] = byte;
    } while (len > 0);
    return i;
}

// Helper: Write an MQTT UTF-8 prefixed string (2-byte big-endian length + data)
int write_mqtt_string(
    uint8_t *buf, 
    size_t capacity,
    const char *str
) {
    uint16_t len = strlen(str);
    buf[0] = (len >> 8) & 0xFF;
    buf[1] = len & 0xFF;
    memcpy(buf + 2, str, len);
    return 2 + len;
}

int connect_tcp(const char *host, const char *port) {
    struct addrinfo hints = {0}, *res;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    if (getaddrinfo(host, port, &hints, &res) != 0) return -1;

    int sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (sock < 0 || connect(sock, res->ai_addr, res->ai_addrlen) < 0) {
        freeaddrinfo(res);
        return -1;
    }
    freeaddrinfo(res);
    return sock;
}

int mqtt_connect(int sock, const char *client_id) {
    uint8_t payload[256];
    int p_idx = 0;

    // Variable Header: Protocol Name ("MQTT"), Level (4 = v3.1.1), Flags (Clean Session = 0x02), Keep Alive (60s)
    p_idx += write_mqtt_string(payload + p_idx, "MQTT");
    payload[p_idx++] = 0x04; // Protocol Level 4 (MQTT 3.1.1)
    payload[p_idx++] = 0x02; // Connect Flags: Clean Session
    payload[p_idx++] = 0x00; // Keep Alive MSB
    payload[p_idx++] = 0x3C; // Keep Alive LSB (60 seconds)

    // Payload: Client ID
    p_idx += write_mqtt_string(payload + p_idx, client_id);

    // Fixed Header
    uint8_t packet[264];
    packet[0] = MQTT_CONNECT;
    int rem_len_bytes = encode_remaining_length(packet + 1, p_idx);
    memcpy(packet + 1 + rem_len_bytes, payload, p_idx);

    int total_len = 1 + rem_len_bytes + p_idx;
    if (send(sock, packet, total_len, 0) != total_len) return -1;

    // Wait for CONNACK (4 bytes: 0x20, 0x02, Session Present, Return Code)
    uint8_t connack[4];
    if (recv(sock, connack, 4, MSG_WAITALL) != 4) return -1;
    if (connack[0] != MQTT_CONNACK || connack[3] != 0x00) {
        fprintf(stderr, "CONNACK failed with code: 0x%02X\n", connack[3]);
        return -1;
    }
    return 0;
}

int mqtt_publish(int sock, const char *topic, const char *message) {
    uint8_t payload[512];
    int p_idx = 0;

    // Variable Header: Topic Name (No Packet ID for QoS 0)
    p_idx += write_mqtt_string(payload + p_idx, topic);

    // Payload: Message bytes (no length prefix for the payload itself)
    size_t msg_len = strlen(message);
    memcpy(payload + p_idx, message, msg_len);
    p_idx += msg_len;

    // Fixed Header (QoS 0, Retain 0, DUP 0)
    uint8_t packet[520];
    packet[0] = MQTT_PUBLISH;
    int rem_len_bytes = encode_remaining_length(packet + 1, p_idx);
    memcpy(packet + 1 + rem_len_bytes, payload, p_idx);

    int total_len = 1 + rem_len_bytes + p_idx;
    return (send(sock, packet, total_len, 0) == total_len) ? 0 : -1;
}



int main(void) {
    int sock = connect_tcp("test.mosquitto.org", "1883");
    if (sock < 0) {
        perror("TCP connect failed");
        return 1;
    }

    if (mqtt_connect(sock, "c_scratch_client_01") < 0) {
        fprintf(stderr, "MQTT connect failed\n");
        close(sock);
        return 1;
    }
    printf("Connected to broker!\n");

    if (mqtt_publish(sock, "test/c_scratch", "Hello from raw C sockets!") == 0) {
        printf("Message published!\n");
    }

    // Graceful DISCONNECT
    uint8_t disconnect_pkt[2] = {MQTT_DISCONNECT, 0x00};
    send(sock, disconnect_pkt, 2, 0);
    close(sock);
    return 0;
}
