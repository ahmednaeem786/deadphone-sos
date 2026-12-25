#pragma once
// Wireless SD Card File Browser (DEADPHONE-FILES @ 192.168.4.1)
// Browse, play (.wav in browser), download, and delete /deadphone_log.csv & /voice/*.wav

static bool sdFilesApActive = false;

static String buildSdFilesHtml() {
  String rows;
  auto addRow = [&](const String &fullPath, size_t sz, bool isWav) {
    String kb = String((sz + 512) / 1024) + " KB";
    rows += "<div class='item'><div class='top'><b>" + fullPath + "</b><span class='sz'>" + kb + "</span></div>";
    if (isWav) {
      rows += "<audio controls preload='none' src='/dl?f=" + fullPath + "'></audio>";
    }
    rows += "<div class='acts'>"
            "<a class='btn dl' href='/dl?f=" + fullPath + "' download>Download</a>"
            "<a class='btn del' href='/rm?f=" + fullPath + "' onclick=\"return confirm('Delete " + fullPath + "?')\">Delete</a>"
            "</div></div>";
  };

  if (sdMounted) {
    if (SD_MMC.exists("/deadphone_log.csv")) {
      File f = SD_MMC.open("/deadphone_log.csv", FILE_READ);
      if (f) { addRow("/deadphone_log.csv", f.size(), false); f.close(); }
    }
    if (SD_MMC.exists("/voice")) {
      File dir = SD_MMC.open("/voice");
      if (dir && dir.isDirectory()) {
        File entry = dir.openNextFile();
        while (entry) {
          if (!entry.isDirectory()) {
            String name = String(entry.name());
            if (!name.startsWith("/")) name = "/voice/" + name;
            else if (!name.startsWith("/voice/")) name = "/voice" + name;
            addRow(name, entry.size(), name.endsWith(".wav"));
          }
          entry.close();
          entry = dir.openNextFile();
        }
        dir.close();
      }
    }
  }
  if (rows.length() == 0) {
    rows = "<div class='item' style='text-align:center;color:#94a3b8'>No files found on MicroSD yet.</div>";
  }

  String h = "<!doctype html><html><head><meta charset='utf-8'>"
             "<meta name='viewport' content='width=device-width,initial-scale=1'>"
             "<title>deadphone-sos SD Files</title><style>"
             "body{background:#000;color:#f8fafc;font-family:-apple-system,sans-serif;margin:0;padding:16px}"
             ".hdr{background:#2563eb;padding:14px;border-radius:16px;text-align:center;font-weight:800;font-size:19px}"
             ".item{background:#181b22;border-radius:16px;padding:14px;margin-top:12px}"
             ".top{display:flex;justify-content:space-between;align-items:center;font-size:14px;word-break:break-all}"
             ".sz{color:#38bdf8;font-size:12px;margin-left:8px;white-space:nowrap}"
             "audio{width:100%;margin-top:10px;height:36px}"
             ".acts{display:flex;gap:10px;margin-top:10px}"
             ".btn{flex:1;text-align:center;padding:10px;border-radius:12px;text-decoration:none;font-weight:700;font-size:14px}"
             ".dl{background:#22c55e;color:#000}.del{background:#3f1518;color:#ff453a}"
             "</style></head><body>"
             "<div class='hdr'>DEADPHONE SD CARD FILES</div>" + rows +
             "<script>(function(){var t=Math.floor(Date.now()/1000);if(t>1700000000)fetch('/sync?t='+t).catch(function(){});})();</script>"
             "</body></html>";
  return h;
}

static void stopSdFilesAp() {
  if (!sdFilesApActive) return;
  helpWebServer.stop();
  dnsServer.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  sdFilesApActive = false;
  Serial.println("[SD-WEB] File Server AP OFF");
}

static void startSdFilesAp() {
  stopHelpAp();
  stopWifiSetupAp();
  stopSdFilesAp();

  WiFi.mode(WIFI_AP);
  WiFi.softAP("DEADPHONE-FILES");
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  delay(100);
  dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
  dnsServer.start(53, "*", WiFi.softAPIP());

  auto redir = []() {
    helpWebServer.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
    helpWebServer.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
    helpWebServer.send(302, "text/plain", "");
  };

  helpWebServer.on("/", HTTP_GET, [redir]() {
    String ipStr = WiFi.softAPIP().toString();
    if (helpWebServer.hostHeader().length() > 0 && helpWebServer.hostHeader() != ipStr) {
      redir();
      return;
    }
    helpWebServer.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
    helpWebServer.send(200, "text/html", buildSdFilesHtml());
  });
  helpWebServer.on("/dl", HTTP_GET, []() {
    String path = helpWebServer.arg("f");
    if (!sdMounted || !path.startsWith("/") || path.indexOf("..") >= 0 || !SD_MMC.exists(path)) {
      helpWebServer.send(404, "text/plain", "File not found");
      return;
    }
    File f = SD_MMC.open(path, FILE_READ);
    if (!f) {
      helpWebServer.send(500, "text/plain", "Open failed");
      return;
    }
    String mime = path.endsWith(".wav") ? "audio/wav" : "text/csv";
    helpWebServer.streamFile(f, mime);
    f.close();
  });
  helpWebServer.on("/rm", HTTP_GET, [redir]() {
    String path = helpWebServer.arg("f");
    if (sdMounted && (path.startsWith("/voice/") || path == "/deadphone_log.csv") && path.indexOf("..") < 0) {
      SD_MMC.remove(path);
      Serial.printf("[SD-WEB] Deleted %s\n", path.c_str());
    }
    redir();
  });
  helpWebServer.on("/sync", []() {
    long long ts = strtoll(helpWebServer.arg("t").c_str(), nullptr, 10);
    if (ts >= 1700000000LL) {
      struct timeval tv { static_cast<time_t>(ts), 0 };
      settimeofday(&tv, nullptr);
    }
    helpWebServer.send(200, "text/plain", "OK");
  });
  helpWebServer.on("/generate_204", redir);
  helpWebServer.on("/gen_204", redir);
  helpWebServer.on("/hotspot-detect.html", redir);
  helpWebServer.on("/connecttest.txt", redir);
  helpWebServer.on("/ncsi.txt", redir);
  helpWebServer.on("/redirect", redir);
  helpWebServer.on("/fwlink", redir);
  helpWebServer.onNotFound(redir);

  helpWebServer.begin();
  sdFilesApActive = true;
  Serial.println("[SD-WEB] File Server ON: DEADPHONE-FILES (192.168.4.1)");
}
