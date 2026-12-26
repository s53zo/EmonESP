/*
   -------------------------------------------------------------------
   EmonESP Serial to Emoncms gateway
   -------------------------------------------------------------------
   Adaptation of Chris Howells OpenEVSE ESP Wifi
   by Trystan Lea, Glyn Hudson, OpenEnergyMonitor
   All adaptation GNU General Public License as below.

   -------------------------------------------------------------------

   This file is part of OpenEnergyMonitor.org project.
   EmonESP is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 3, or (at your option)
   any later version.
   EmonESP is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.
   You should have received a copy of the GNU General Public License
   along with EmonESP; see the file COPYING.  If not, write to the
   Free Software Foundation, Inc., 59 Temple Place - Suite 330,
   Boston, MA 02111-1307, USA.
*/

#include "emonesp.h"
#include "wifi.h"
#include "wifi_policy.h"
#include "button_policy.h"
extern "C" {
#include <user_interface.h>
}
#include "app_config.h"
#include <ESP8266WiFi.h>              // Connect to Wifi
#include <ESP8266mDNS.h>              // Resolve URL for update server etc.
#include <DNSServer.h>                // Required for captive portal

DNSServer dnsServer;                  // Create class DNS server, captive portal re-direct
const byte DNS_PORT = 53;

// Access Point SSID, password & IP address. SSID will be softAP_ssid + chipID to make SSID unique
// const char *softAP_ssid = "emonESP";
const char* softAP_password = "";
IPAddress apIP(192, 168, 4, 1);
IPAddress netMsk(255, 255, 255, 0);
int apClients = 0;

// Wifi Network Strings
String connected_network = "";
String ipaddress = "";

// The SDK owns one shared scan buffer. Never overlap it with the web UI.
static bool roamingScan = false;
static uint32_t webScanAt = 0;
static bool webScanActive = false;
static WifiPolicy policy;
static bool seenIP = false;
uint32_t wifi_reconnects = 0;
uint8_t wifi_last_reason = 0;

bool wifi_web_scan_allowed() {
  if (roamingScan || Update.isRunning() ||
      (wifi_mode_is_sta_only() && !WiFi.isConnected())) return false;
  webScanAt = millis();
  webScanActive = true;
  return true;
}

// The SDK owns the linked list only during this callback. Keep one BSSID,
// never a second copy of the results. Reassociate later in the main loop.
static uint8_t activeBssid[6];
uint32_t wifi_uptime = 0;

void wifi_bssid(char *out) {
  snprintf_P(out, 18, PSTR("%02X:%02X:%02X:%02X:%02X:%02X"),
             activeBssid[0], activeBssid[1], activeBssid[2],
             activeBssid[3], activeBssid[4], activeBssid[5]);
}

static uint8_t scanSsid[33];
static uint32_t scanStarted;
static WifiCandidate candidate;
static bool ready = false;

static void scanDone(void *result, STATUS status) {
  if (!roamingScan) return;
  if (status == OK) {
    for (auto *ap = static_cast<bss_info *>(result); ap; ap = STAILQ_NEXT(ap, next)) {
      if (ap->authmode != AUTH_WPA2_PSK && ap->authmode != AUTH_WPA_WPA2_PSK) continue;
      candidate.consider(activeBssid, esid.c_str(), esid.length(),
                         ap->bssid, ap->ssid, ap->ssid_len, ap->rssi);
    }
  }
  ready = true;
}

static void startScan(uint32_t now) {
  if (!epass.length() || esid.length() > 32) return;
  memcpy(scanSsid, esid.c_str(), esid.length() + 1);
  scan_config config = {};
  config.ssid = scanSsid;
  config.channel = 0; // All channels allowed by the radio's regulatory domain.
  candidate = WifiCandidate();
  ready = false;
  scanStarted = now;
  roamingScan = true;
  if (!wifi_station_scan(&config, scanDone)) roamingScan = false;
}

static void finishScan(uint32_t now, bool eligible) {
  if (!ready && now - scanStarted < 15000UL) return;
  roamingScan = false;
  if (ready && eligible && WiFi.isConnected() &&
      WifiPolicy::improves(WiFi.RSSI(), candidate.level)) {
    // Target this AP only for this attempt. Ordinary retries clear the BSSID.
    WiFi.disconnect(false);
    WiFi.begin(esid.c_str(), epass.c_str(), 0, candidate.id);
  }
}

#ifdef WIFI_LED
#ifndef WIFI_LED_ON_STATE
#define WIFI_LED_ON_STATE LOW
#endif

#ifndef WIFI_LED_AP_TIME
#define WIFI_LED_AP_TIME 1000
#endif

#ifndef WIFI_LED_AP_CONNECTED_TIME
#define WIFI_LED_AP_CONNECTED_TIME 100
#endif

#ifndef WIFI_LED_STA_CONNECTING_TIME
#define WIFI_LED_STA_CONNECTING_TIME 500
#endif

int wifiLedState = !WIFI_LED_ON_STATE;
uint32_t lastLedChange = 0;
#endif

#ifndef WIFI_BUTTON
#define WIFI_BUTTON 0
#endif

#ifndef WIFI_BUTTON_AP_TIMEOUT
#define WIFI_BUTTON_AP_TIMEOUT              (5 * 1000)
#endif

#ifndef WIFI_BUTTON_FACTORY_RESET_TIMEOUT
#define WIFI_BUTTON_FACTORY_RESET_TIMEOUT   (10 * 1000)
#endif

static ButtonPolicy buttonPolicy;
static bool shortPress = false;

bool wifi_take_button_press() {
  const bool pending = shortPress;
  shortPress = false;
  return pending;
}

// -------------------------------------------------------------------
// Start Access Point
// Access point is used for wifi network selection
// -------------------------------------------------------------------
void
startAP() {
  roamingScan = false;
  DBUGLN("Starting AP");

  if (wifi_mode_is_sta()) {
    WiFi.disconnect(true);
  }

  WiFi.enableAP(true);

  WiFi.softAPConfig(apIP, apIP, netMsk);
  // Create Unique SSID e.g "emonESP_XXXXXX"
  // String softAP_ssid_ID = String(softAP_ssid) + "_" + String(node_id);
  // Pick a random channel out of 1, 6 or 11
  int channel = (random(3) * 5) + 1;
  WiFi.softAP(node_name.c_str(), softAP_password, channel);

  // Setup the DNS server redirecting all the domains to the apIP
  dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
  dnsServer.start(DNS_PORT, "*", apIP);

  IPAddress myIP = WiFi.softAPIP();
  char tmpStr[40];
  sprintf(tmpStr, "%d.%d.%d.%d", myIP[0], myIP[1], myIP[2], myIP[3]);
  DEBUG.print(F("AP IP Address: "));
  DEBUG.println(tmpStr);
  ipaddress = tmpStr;
    
  apClients = 0;
}

// -------------------------------------------------------------------
// Start Client, attempt to connect to Wifi network
// -------------------------------------------------------------------
void
startClient()
{
  DEBUG.print(F("Connecting to SSID: "));
  DEBUG.println(esid.c_str());
  //DEBUG.print(F(" PSK:"));
  //DEBUG.println(epass.c_str());
  
  policy.transition(millis(), false);

  WiFi.begin(esid.c_str(), epass.c_str());
  WiFi.hostname(node_name.c_str());
  WiFi.enableSTA(true);
}

static void wifi_start()
{
  // 1) If no network configured start up access point
  DBUGVAR(esid);
  if (esid == 0 || esid == "")
  {
    startAP();
  }
  // 2) else try and connect to the configured network
  else 
  {
    startClient();
  }
}

void wifi_onStationModeGotIP(const WiFiEventStationModeGotIP &event)
{
  #ifdef WIFI_LED
    wifiLedState = WIFI_LED_ON_STATE;
    digitalWrite(WIFI_LED, wifiLedState);
  #endif

  IPAddress myAddress = WiFi.localIP();
  char tmpStr[40];
  sprintf_P(tmpStr, PSTR("%d.%d.%d.%d"), myAddress[0], myAddress[1], myAddress[2], myAddress[3]);
  ipaddress = tmpStr;
  DEBUG.print(F("Connected, IP: "));
  DEBUG.println(tmpStr);

  // Copy the connected network and ipaddress to global strings for use in status request
  connected_network = esid;

  // Clear any error state
  if (seenIP) ++wifi_reconnects;
  seenIP = true;

  if (MDNS.begin(node_name.c_str())) {
    MDNS.addService("http", "tcp", 80);
    MDNSResponder::hMDNSService hService = MDNS.addService(NULL, "emonesp", "tcp", 80);
    if(hService) {
      MDNS.addServiceTxt(hService, "node_type", node_type.c_str());
    }
  } else {
    DEBUG_PORT.println(F("Failed to start mDNS"));
  }
}

void wifi_onStationModeDisconnected(const WiFiEventStationModeDisconnected &event)
{
  DBUG("WiFi dissconnected: ");
  DBUGLN(
  WIFI_DISCONNECT_REASON_UNSPECIFIED == event.reason ? F("WIFI_DISCONNECT_REASON_UNSPECIFIED") :
  WIFI_DISCONNECT_REASON_AUTH_EXPIRE == event.reason ? F("WIFI_DISCONNECT_REASON_AUTH_EXPIRE") :
  WIFI_DISCONNECT_REASON_AUTH_LEAVE == event.reason ? F("WIFI_DISCONNECT_REASON_AUTH_LEAVE") :
  WIFI_DISCONNECT_REASON_ASSOC_EXPIRE == event.reason ? F("WIFI_DISCONNECT_REASON_ASSOC_EXPIRE") :
  WIFI_DISCONNECT_REASON_ASSOC_TOOMANY == event.reason ? F("WIFI_DISCONNECT_REASON_ASSOC_TOOMANY") :
  WIFI_DISCONNECT_REASON_NOT_AUTHED == event.reason ? F("WIFI_DISCONNECT_REASON_NOT_AUTHED") :
  WIFI_DISCONNECT_REASON_NOT_ASSOCED == event.reason ? F("WIFI_DISCONNECT_REASON_NOT_ASSOCED") :
  WIFI_DISCONNECT_REASON_ASSOC_LEAVE == event.reason ? F("WIFI_DISCONNECT_REASON_ASSOC_LEAVE") :
  WIFI_DISCONNECT_REASON_ASSOC_NOT_AUTHED == event.reason ? F("WIFI_DISCONNECT_REASON_ASSOC_NOT_AUTHED") :
  WIFI_DISCONNECT_REASON_DISASSOC_PWRCAP_BAD == event.reason ? F("WIFI_DISCONNECT_REASON_DISASSOC_PWRCAP_BAD") :
  WIFI_DISCONNECT_REASON_DISASSOC_SUPCHAN_BAD == event.reason ? F("WIFI_DISCONNECT_REASON_DISASSOC_SUPCHAN_BAD") :
  WIFI_DISCONNECT_REASON_IE_INVALID == event.reason ? F("WIFI_DISCONNECT_REASON_IE_INVALID") :
  WIFI_DISCONNECT_REASON_MIC_FAILURE == event.reason ? F("WIFI_DISCONNECT_REASON_MIC_FAILURE") :
  WIFI_DISCONNECT_REASON_4WAY_HANDSHAKE_TIMEOUT == event.reason ? F("WIFI_DISCONNECT_REASON_4WAY_HANDSHAKE_TIMEOUT") :
  WIFI_DISCONNECT_REASON_GROUP_KEY_UPDATE_TIMEOUT == event.reason ? F("WIFI_DISCONNECT_REASON_GROUP_KEY_UPDATE_TIMEOUT") :
  WIFI_DISCONNECT_REASON_IE_IN_4WAY_DIFFERS == event.reason ? F("WIFI_DISCONNECT_REASON_IE_IN_4WAY_DIFFERS") :
  WIFI_DISCONNECT_REASON_GROUP_CIPHER_INVALID == event.reason ? F("WIFI_DISCONNECT_REASON_GROUP_CIPHER_INVALID") :
  WIFI_DISCONNECT_REASON_PAIRWISE_CIPHER_INVALID == event.reason ? F("WIFI_DISCONNECT_REASON_PAIRWISE_CIPHER_INVALID") :
  WIFI_DISCONNECT_REASON_AKMP_INVALID == event.reason ? F("WIFI_DISCONNECT_REASON_AKMP_INVALID") :
  WIFI_DISCONNECT_REASON_UNSUPP_RSN_IE_VERSION == event.reason ? F("WIFI_DISCONNECT_REASON_UNSUPP_RSN_IE_VERSION") :
  WIFI_DISCONNECT_REASON_INVALID_RSN_IE_CAP == event.reason ? F("WIFI_DISCONNECT_REASON_INVALID_RSN_IE_CAP") :
  WIFI_DISCONNECT_REASON_802_1X_AUTH_FAILED == event.reason ? F("WIFI_DISCONNECT_REASON_802_1X_AUTH_FAILED") :
  WIFI_DISCONNECT_REASON_CIPHER_SUITE_REJECTED == event.reason ? F("WIFI_DISCONNECT_REASON_CIPHER_SUITE_REJECTED") :
  WIFI_DISCONNECT_REASON_BEACON_TIMEOUT == event.reason ? F("WIFI_DISCONNECT_REASON_BEACON_TIMEOUT") :
  WIFI_DISCONNECT_REASON_NO_AP_FOUND == event.reason ? F("WIFI_DISCONNECT_REASON_NO_AP_FOUND") :
  WIFI_DISCONNECT_REASON_AUTH_FAIL == event.reason ? F("WIFI_DISCONNECT_REASON_AUTH_FAIL") :
  WIFI_DISCONNECT_REASON_ASSOC_FAIL == event.reason ? F("WIFI_DISCONNECT_REASON_ASSOC_FAIL") :
  WIFI_DISCONNECT_REASON_HANDSHAKE_TIMEOUT == event.reason ? F("WIFI_DISCONNECT_REASON_HANDSHAKE_TIMEOUT") :
  F("UNKNOWN"));

  roamingScan = false;
  wifi_last_reason = event.reason;

  MDNS.end();
}

void
wifi_setup() {
#ifdef WIFI_LED
  pinMode(WIFI_LED, OUTPUT);
  digitalWrite(WIFI_LED, wifiLedState);
#endif

#if WIFI_BUTTON != WIFI_LED
  pinMode(WIFI_BUTTON, INPUT_PULLUP);
#endif
  randomSeed(analogRead(0));

  // If we have an SSID configured at this point we have likely
  // been running another firmware, clear the results
  if(wifi_is_client_configured()) {
    WiFi.persistent(true);
    WiFi.disconnect();
    ESP.eraseConfig();
  }

  // Stop the WiFi module
  WiFi.persistent(false);
  WiFi.mode(WIFI_OFF);

  static auto _onStationModeConnected = WiFi.onStationModeConnected([](const WiFiEventStationModeConnected &event) {
    memcpy(activeBssid, event.bssid, sizeof(activeBssid));
    DBUGF("Connected to %s", event.ssid.c_str());
  });
  static auto _onStationModeGotIP = WiFi.onStationModeGotIP(wifi_onStationModeGotIP);
  static auto _onStationModeDisconnected = WiFi.onStationModeDisconnected(wifi_onStationModeDisconnected);
  static auto _onSoftAPModeStationConnected = WiFi.onSoftAPModeStationConnected([](const WiFiEventSoftAPModeStationConnected &event) {
    apClients++;
  });
  static auto _onSoftAPModeStationDisconnected = WiFi.onSoftAPModeStationDisconnected([](const WiFiEventSoftAPModeStationDisconnected &event) {
    apClients--;
  });

  wifi_start();
}

void wifi_loop() 
{
  Profile_Start(wifi_loop);

  bool isClient = wifi_mode_is_sta();
  bool isClientOnly = wifi_mode_is_sta_only();
//  bool isAp = wifi_mode_is_ap();
  bool isApOnly = wifi_mode_is_ap_only();

  if(isClient) {
    MDNS.update();
  }
#ifdef WIFI_LED
  if (isApOnly || !WiFi.isConnected()) {
    const uint32_t interval = isApOnly ?
        (apClients ? WIFI_LED_AP_CONNECTED_TIME : WIFI_LED_AP_TIME) :
        WIFI_LED_STA_CONNECTING_TIME;
    const uint32_t tick = millis();
    if (tick - lastLedChange >= interval) {
      lastLedChange = tick;
      wifiLedState = !wifiLedState;
      digitalWrite(WIFI_LED, wifiLedState);
    }
  }
#endif

#if defined(WIFI_LED) && WIFI_BUTTON == WIFI_LED
  digitalWrite(WIFI_BUTTON, HIGH);
  pinMode(WIFI_BUTTON, INPUT_PULLUP);
#endif

  // Pressing the boot button for 5 seconds will turn on AP mode, 10 seconds will factory reset
  int button = digitalRead(WIFI_BUTTON);

#if defined(WIFI_LED) && WIFI_BUTTON == WIFI_LED
  pinMode(WIFI_BUTTON, OUTPUT);
  digitalWrite(WIFI_LED, wifiLedState);
#endif

  switch (buttonPolicy.sample(millis(), button == WIFI_BUTTON_PRESSED_STATE,
                              Update.isRunning(), WIFI_BUTTON_AP_TIMEOUT,
                              WIFI_BUTTON_FACTORY_RESET_TIMEOUT)) {
    case ButtonPolicy::Toggle: shortPress = true; break;
    case ButtonPolicy::Setup: startAP(); break;
    case ButtonPolicy::Reset:
      config_reset();
      ESP.eraseConfig();
      delay(50);
      ESP.reset();
      break;
    default: break;
  }

  // Rate-limit work even when the main loop spins thousands of times per second.
  static uint32_t lastTick = 0;
  const uint32_t now = millis();
  if (now - lastTick >= 1000UL) {
    const uint32_t seconds = (now - lastTick) / 1000UL;
    lastTick += seconds * 1000UL;
    wifi_uptime += seconds;
    const bool running = !Update.isRunning();
    // Release unclaimed UI results if the browser stopped polling.
    if (webScanActive && now - webScanAt >= 15000UL &&
        WiFi.scanComplete() != WIFI_SCAN_RUNNING) {
      WiFi.scanDelete();
      webScanActive = false;
    }
    if (roamingScan) {
      finishScan(now, running && isClientOnly);
    } else if (running && isClientOnly && esid.length() &&
               !(webScanActive && now - webScanAt < 15000UL &&
                 WiFi.scanComplete() == WIFI_SCAN_RUNNING)) {
      bool online = WiFi.isConnected();
      bool due = online && policy.sampleDue(now);
      bool available = due && !webScanActive &&
                       WiFi.scanComplete() != WIFI_SCAN_RUNNING &&
                       ESP.getFreeHeap() >= 16000 && ESP.getMaxFreeBlockSize() >= 4096;
      switch (policy.tick(now, online, due ? WiFi.RSSI() : 0, available)) {
        case WifiPolicy::Scan:
          startScan(now);
          break;
        case WifiPolicy::Retry:
          // Forget any previously selected BSSID, including one that disappeared.
          WiFi.begin(esid.c_str(), epass.c_str());
          break;
        default: break;
      }
    }
  }

  dnsServer.processNextRequest(); // Captive portal DNS re-dierct

  Profile_End(wifi_loop, 5);
}

void wifi_restart() {
  wifi_disconnect();
  wifi_start();
}

void wifi_disconnect() {
  roamingScan = false;
  wifi_turn_off_ap();
  if (wifi_mode_is_sta()) {
    WiFi.disconnect(true);
  }
}

void wifi_turn_off_ap()
{
  if(wifi_mode_is_ap())
  {
    WiFi.softAPdisconnect(true);
    dnsServer.stop();
  }
}

void wifi_turn_on_ap()
{
  DBUGF("wifi_turn_on_ap %d", WiFi.getMode());
  if(!wifi_mode_is_ap()) {
    startAP();
  }
}

bool wifi_client_connected()
{
  return WiFi.isConnected() && (WIFI_STA == (WiFi.getMode() & WIFI_STA));
}
