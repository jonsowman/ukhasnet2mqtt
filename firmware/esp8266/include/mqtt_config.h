#ifndef UKHAS_MQTT_CONFIG_H
#define UKHAS_MQTT_CONFIG_H

/* No TLS support on this build. */
typedef enum {
    NO_TLS = 0,
} TLS_LEVEL;

#define DEFAULT_SECURITY        NO_TLS

#define MQTT_BUF_SIZE           1024
#define MQTT_KEEPALIVE          60
#define MQTT_RECONNECT_TIMEOUT  5
#define QUEUE_BUFFER_SIZE       1024

/* MQTT 3.1.1 (modern brokers; works with Mosquitto). */
#define PROTOCOL_NAMEv311

#endif /* UKHAS_MQTT_CONFIG_H */
