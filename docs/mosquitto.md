# Mosquitto ACL example

This project uses topics in the form `devices/<device_token>/...`.
Assign each user access only to their device tokens.

1) Create a password file (use a hashed user_id as the username):
```
sudo mosquitto_passwd -c /etc/mosquitto/passwd <user_hash_hex>
```

2) Create an ACL file based on `mosquitto.acl.example`:
```
sudo cp mosquitto.acl.example /etc/mosquitto/acl
sudo nano /etc/mosquitto/acl
```

3) Enable ACL and password files in Mosquitto (see `mosquitto.conf.example`):
```
sudo cp mosquitto.conf.example /etc/mosquitto/conf.d/iot.conf
```

4) Restart Mosquitto:
```
sudo systemctl restart mosquitto
```
