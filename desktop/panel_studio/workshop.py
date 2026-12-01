"""Workshop inventory, USB reservations and on-site proof confirmation."""
from __future__ import annotations

import base64
import csv
import json
import re
import time
from urllib.parse import urlsplit

from .protocol import make_config_command
from pathlib import Path

from PySide6.QtCore import Qt, QTimer, QUrl, Signal
from PySide6.QtGui import QDesktopServices, QGuiApplication
from PySide6.QtNetwork import QNetworkAccessManager, QNetworkRequest
from PySide6.QtWidgets import (QComboBox, QDialog, QFileDialog, QFormLayout, QHBoxLayout, QLabel,
                               QLineEdit, QMessageBox, QPushButton, QStackedWidget, QVBoxLayout, QWidget)


class Workshop(QWidget):
    connect_requested = Signal(str)
    scan_requested = Signal()

    def __init__(self, controller, demo=False, preferences=None):
        super().__init__()
        self.controller = controller
        self.demo = demo
        self.preferences = preferences
        self.resume_panel = None
        self.list_path = ""
        self.saved_panels = QComboBox()
        self.saved_panels.addItem("Panel auswählen …")
        if preferences is not None and not demo:
            preferences.beginGroup("workshop/panels")
            self.saved_panels.addItems(preferences.childGroups())
            preferences.endGroup()
        self.network = QNetworkAccessManager(self)
        self.preview_token = ""
        self.waiting_for_usb = None
        self.inventory_worker = None
        self.inflight = None
        self.pending_credentials = None
        self.saving_credentials = False
        self.after_clock = None
        self.delivery_needs_clock = True
        layout = QVBoxLayout(self)
        introduction = QLabel("Ein Panel per USB einem Montageort zuordnen. Halten Sie das Panel mit seinem Etikett, die Arbeitsliste und Ihr Werkstattpasswort bereit.")
        introduction.setWordWrap(True)
        layout.addWidget(introduction)
        launch = QPushButton("Werkstatt-Assistent öffnen")
        launch.setToolTip("Geführte Einrichtung für Inventarisierung, Reservierung und Aktivierung eines Panels starten.")
        launch.setProperty("primary", True)
        layout.addWidget(launch)
        layout.addStretch()
        self.dialog = QDialog(self)
        self.dialog.setWindowTitle("Panel einrichten")
        self.dialog.resize(660, 440)
        launch.clicked.connect(self.open_dialog)
        dialog_layout = QVBoxLayout(self.dialog)
        self.form = QWidget()
        form_layout = QVBoxLayout(self.form)
        self.heading = QLabel()
        self.heading.setStyleSheet("font-size: 18px; font-weight: bold")
        form_layout.addWidget(self.heading)
        self.context = QLabel()
        self.context.setTextFormat(Qt.TextFormat.PlainText)
        self.context.setWordWrap(True)
        form_layout.addWidget(self.context)
        self.pages = QStackedWidget()
        form_layout.addWidget(self.pages)
        dialog_layout.addWidget(self.form)
        self.proof_request = False
        self.reserved_hardware = None
        self.server = QLineEdit()
        self.server.setPlaceholderText("https://192.168.51.50:8443/panel-management")
        self.server.setToolTip("HTTPS-Adresse des Panel-Management-Dienstes einschließlich Anwendungspfad eingeben.")
        self.user = QLineEdit()
        self.user.setToolTip("Benutzernamen des berechtigten Werkstattkontos eingeben.")
        self.password = QLineEdit()
        self.password.setEchoMode(QLineEdit.EchoMode.Password)
        self.password.setToolTip("Passwort des Werkstattkontos eingeben; es wird nicht im Klartext angezeigt.")
        self.orders = QComboBox()
        self.orders.setPlaceholderText("Zuerst „Arbeitsliste öffnen“ wählen")
        self.orders.setEnabled(False)
        self.orders.setToolTip("Geprüften Montageauftrag auswählen und Beamline sowie Modell abgleichen.")
        self.label_id = QLineEdit()
        self.label_id.setToolTip("Öffentliche Panel-ID vom Geräteetikett eingeben oder QR-Code-Inhalt übernehmen.")
        self.location = QLineEdit()
        self.location.setReadOnly(True)
        self.location.setToolTip("Wird aus dem ausgewählten Auftrag übernommen. Vor der Aktivierung den tatsächlichen Montageort prüfen.")
        self.orders.currentIndexChanged.connect(self.sync_location)
        self.proof = QLineEdit()
        self.proof.setMaxLength(6)
        self.proof.setToolTip("Sechsstelligen Prüfcode eingeben, der auf dem Paneldisplay angezeigt wird.")
        self.port_choice = QComboBox()
        self.port_choice.setToolTip("Seriellen USB-Port des anzuschließenden Panels auswählen.")
        self.usb_setup = QWidget()
        port_row = QHBoxLayout(self.usb_setup)
        port_row.setContentsMargins(0, 0, 0, 0)
        port_row.addWidget(self.port_choice, 1)
        scan = QPushButton("Ports suchen")
        scan.setToolTip("Verfügbare serielle USB-Ports neu erkennen.")
        scan.clicked.connect(lambda: self.scan_requested.emit())
        port_row.addWidget(scan)
        connect = QPushButton("Verbinden")
        connect.setToolTip("USB-Konsole am gewählten Panel-Port öffnen oder bestehende Verbindung trennen.")
        connect.clicked.connect(lambda: self.connect_requested.emit(self.port_choice.currentData() or ""))
        port_row.addWidget(connect)
        self.usb_status = QLabel()
        self.usb_status.setWordWrap(True)
        form_layout.insertWidget(2, self.usb_status)
        form_layout.insertWidget(3, self.usb_setup)
        self.steps = (
            ("Anmelden und Arbeitsliste öffnen",
             "Der Verwaltungsdienst prüft Ihre Arbeitsliste. Laden Sie für ein bekanntes Panel zuerst dessen Angaben. Geben Sie das Werkstattpasswort ein und öffnen Sie die CSV- oder JSON-Datei.",
             [("Gespeichertes Panel laden", self.saved_panels), ("Verwaltungsdienst", self.server),
              ("Werkstattkonto", self.user), ("Passwort", self.password)],
             [("Arbeitsliste öffnen", self.preview)]),
            ("Auftrag auswählen",
             "Wählen Sie die Beamline und vergleichen Sie Standort und Modell. Prüfen Sie die Vorschau unten für alle Einträge. Beim Übernehmen werden neue Aufträge aus der gesamten Liste angelegt.",
             [("Auftrag", self.orders), ("Montageort aus Auftrag", self.location)],
             [("Vorschau übernehmen", self.apply)]),
            ("Panel identifizieren",
             "Verbinden Sie das Panel über USB. Vergleichen Sie die ID mit dem gedruckten Etikett oder scannen Sie es ein. Studio liest die Hardwarekennung und gleicht sie mit dem Inventar ab.",
             [("Panel-ID vom QR-Etikett", self.label_id)],
             [("USB-Gerät inventarisieren", lambda: self.read_usb("inventory"))]),
            ("Gerät für den Standort reservieren",
             "Prüfen Sie Panel und Auftrag oben. Die Reservierung bereitet ein Prüfschild für dieses Gerät vor. Ein vorhandenes Schild am Standort bleibt bis zur Aktivierung zugeordnet.",
             [], [("Gerät reservieren", lambda: self.read_usb("reserve"))]),
            ("Gerätekonto einrichten",
             "Das Panel braucht einen persönlichen Zugang für Bild und Einstellungen. Lassen Sie USB verbunden. Studio prüft das Vertrauensprofil und überträgt die Zugangsdaten. Bei einem bereits eingerichteten Gerät können Sie den Abruf mit dem vorhandenen Zugang versuchen.",
             [], [("Gerätekonto einrichten", lambda: self.read_usb("issue")),
                  ("Mit vorhandenem Gerätekonto zum Prüfschild", lambda: self.go_to(5)),
                  ("Zweitschlüssel übertragen", lambda: self.read_usb("rotate")),
                  ("Werkstattzeit über USB übertragen", lambda: self.set_clock())]),
            ("Prüfschild abrufen",
             "Das Panel benötigt sein WLAN. Starten Sie den Bildabruf und warten Sie, bis am Display das Prüfschild mit sechs Ziffern erscheint. Ist es bereits sichtbar, gehen Sie direkt zur Montage.",
             [], [("Prüfschild am Panel abrufen", self.fetch_proof),
                  ("Prüfschild ist sichtbar · zur Montage", lambda: self.go_to(6))]),
            ("Montage bestätigen",
             "Vergleichen Sie am Montageort Etikett, Beamline und Standort. Lesen Sie den sechsstelligen Code direkt vom Display. Für die Aktivierung muss im Editor ein reguläres Schild für die Beamline freigegeben sein. Bei einem Austausch wird das bisherige Gerät gesperrt.",
             [("Code vom Prüfschild", self.proof)], [("Standort aktivieren", self.activate),
                  ("Schildeditor für die Freigabe öffnen", self.open_editor),
                  ("Editor-Link für privates Fenster kopieren", lambda: self.open_editor(copy=True))]),
            ("Zuordnung aktiviert",
             "Beim nächsten Bildabruf erhält dieses Panel das freigegebene Schild seiner Beamline. Prüfen Sie den Bildinhalt am Display.",
             [], [("Weiteres Panel einrichten", self.start_another), ("Assistent schließen", self.dialog.close)]),
        )
        for step_index, (_, instructions, fields, actions) in enumerate(self.steps):
            page = QWidget()
            rows = QFormLayout(page)
            explanation = QLabel(instructions)
            explanation.setWordWrap(True)
            rows.addRow(explanation)
            for label, field in fields:
                if label == "Gespeichertes Panel laden":
                    field.setToolTip("Gespeicherte Panel-ID wählen, um ihre bekannten Angaben wieder aufzunehmen.")
                elif label == "Auftrag":
                    field.setToolTip("Beamline-Auftrag aus der zuvor geprüften Arbeitsliste auswählen.")
                elif label == "Montageort aus Auftrag":
                    field.setToolTip("Wird aus dem gewählten Auftrag übernommen; den tatsächlichen Montageort vor Aktivierung prüfen.")
                rows.addRow(label, field)
            for action_index, (label, action) in enumerate(actions):
                if step_index == 4 and action_index == 2:
                    maintenance = QPushButton("Wartung und Schlüsselwechsel anzeigen")
                    maintenance.setToolTip("Zusätzliche Aktionen für bereits eingerichtete Panels einblenden.")
                    maintenance.setCheckable(True)
                    rows.addRow(maintenance)
                button = QPushButton(label)
                action_hints = {
                    "Arbeitsliste öffnen": "CSV- oder JSON-Arbeitsliste auswählen und vom Verwaltungsdienst prüfen lassen.",
                    "Vorschau übernehmen": "Geprüfte Aufträge in die Werkstattverwaltung übernehmen.",
                    "USB-Gerät inventarisieren": "USB-Panel-ID auslesen und mit Etikett sowie Inventar vergleichen.",
                    "Gerät reservieren": "Das geprüfte Panel vorläufig dem gewählten Montageauftrag zuordnen.",
                    "Gerätekonto einrichten": "Persönlichen Panel-Zugang erzeugen und sicher über USB übertragen.",
                    "Mit vorhandenem Gerätekonto zum Prüfschild": "Bei bestehendem Gerätekonto direkt mit dem Abruf des Prüfschilds fortfahren.",
                    "Zweitschlüssel übertragen": "Einen vorbereiteten zweiten Geräteschlüssel per USB übertragen.",
                    "Werkstattzeit über USB übertragen": "Die aktuelle Werkstattzeit für die lokale Paneluhr übertragen.",
                    "Prüfschild am Panel abrufen": "Panel zum Abruf des Prüfschilds auffordern; den sechsstelligen Code am Display ablesen.",
                    "Prüfschild ist sichtbar · zur Montage": "Bestätigen, dass das Prüfschild sichtbar ist, und zur Montageprüfung wechseln.",
                    "Standort aktivieren": "Zuordnung nach Prüfung von Etikett, Beamline, Montageort und Displaycode aktivieren.",
                    "Schildeditor für die Freigabe öffnen": "Panel-Manager öffnen, um das reguläre Schild der Beamline freizugeben.",
                    "Editor-Link für privates Fenster kopieren": "Editor-Link kopieren, damit er in einem privaten Browserfenster geöffnet werden kann.",
                    "Weiteres Panel einrichten": "Den Assistenten für die Einrichtung eines weiteren Panels zurücksetzen.",
                    "Assistent schließen": "Werkstatt-Assistent schließen.",
                }
                button.setToolTip(action_hints.get(label, instructions))
                button.setProperty("primary", action_index == 0)
                if step_index == 4 and action_index >= 2:
                    button.hide()
                    if action_index == 3:
                        self.clock_button = button
                        self.maintenance = maintenance
                        maintenance.toggled.connect(self.update_clock_button)
                    else:
                        maintenance.toggled.connect(button.setVisible)
                button.setAutoDefault(False)
                button.clicked.connect(action)
                rows.addRow(button)
            self.pages.addWidget(page)
        controls = QHBoxLayout()
        self.back = QPushButton("Zurück")
        self.back.setToolTip("Zum vorherigen Schritt des Werkstatt-Assistenten wechseln.")
        self.back.clicked.connect(self.previous_step)
        controls.addWidget(self.back)
        self.release = QPushButton("Reservierung aufheben …")
        self.release.setToolTip("Vorläufige Reservierung aufheben; die bisherige Standortzuordnung bleibt bestehen.")
        self.release.clicked.connect(self.cancel)
        controls.addWidget(self.release)
        form_layout.addLayout(controls)
        self.result = QLabel()
        self.result.setTextFormat(Qt.TextFormat.PlainText)
        self.result.setWordWrap(True)
        self.result.setProperty("role", "note")
        dialog_layout.addWidget(self.result)
        self.cancel_wait = QPushButton("Warten auf USB abbrechen")
        self.cancel_wait.setToolTip("Den laufenden Warteschritt abbrechen, während auf eine USB-Antwort gewartet wird.")
        self.cancel_wait.clicked.connect(self.cancel_inventory_wait)
        self.cancel_wait.hide()
        dialog_layout.addWidget(self.cancel_wait)
        for button in self.dialog.findChildren(QPushButton):
            button.setAutoDefault(False)
        self.go_to(0)
        for field in (self.server, self.user, self.password):
            field.textChanged.connect(self.reset_session)
        self.server.textEdited.connect(self.clear_saved_selection)
        self.user.textEdited.connect(self.clear_saved_selection)
        self.orders.activated.connect(self.clear_saved_selection)
        self.label_id.textEdited.connect(self.clear_saved_selection)
        self.saved_panels.textActivated.connect(self.load_panel)
        self.label_id.textChanged.connect(self.restore_proof)
        self.label_id.editingFinished.connect(self.remember_panel)
        self.proof.textEdited.connect(self.remember_panel)
        self.controller.reply_received.connect(self.usb_reply)
        self.controller.state_changed.connect(self.usb_state_changed)
        self.setEnabled(not demo)
        if preferences is not None and not demo:
            last_panel = preferences.value("workshop/lastPanel", "", type=str)
            if not preferences.contains("workshop/lastPanel") and self.saved_panels.count() == 2:
                last_panel = self.saved_panels.itemText(1)
            if last_panel:
                self.load_panel(last_panel)

    def update_clock_button(self):
        self.clock_button.setVisible(self.delivery_needs_clock and self.maintenance.isChecked())

    def open_dialog(self):
        self.dialog.show()
        self.dialog.raise_()
        self.dialog.activateWindow()

    def go_to(self, index):
        self.pages.setCurrentIndex(index)
        self.heading.setText(f"Schritt {index + 1} von {len(self.steps)} · {self.steps[index][0]}")
        self.update_context()
        self.update_usb_controls()
        self.back.setVisible(0 < index < 7)
        self.release.setVisible(4 <= index <= 6)

    def update_usb_controls(self, message=None):
        usb_step = 2 <= self.pages.currentIndex() <= 5
        self.usb_status.setVisible(usb_step)
        self.usb_setup.setVisible(usb_step and self.controller.worker is None)
        if message:
            self.usb_status.setText(message)
        elif self.controller.worker is None:
            self.usb_status.setText("Panel per USB anschließen, Port wählen und verbinden.")
        else:
            self.usb_status.setText(f"USB verbunden · {getattr(self.controller, 'port', '')}")

    def update_context(self):
        item = self.orders.currentData()
        parts = []
        if item and self.pages.currentIndex() >= 1:
            order = item["order"]
            parts.append(f"Auftrag {order['beamline']} · Standort {order['location']} · {order['model']}")
            if item.get("activePanel") and self.pages.currentIndex() < 7:
                parts.append(f"Bisher zugeordnet: {item['activePanel']}")
        if self.label_id.text().strip() and self.pages.currentIndex() >= 2:
            parts.append("Panel " + self.label_id.text().strip())
        self.context.setText("\n".join(parts))

    def previous_step(self):
        index = self.pages.currentIndex()
        self.go_to(0 if index == 2 and not self.preview_token else max(0, index - 1))
        self.result.clear()

    def start_another(self):
        self.reset_session()
        self.clear_saved_selection()
        self.label_id.clear()
        self.proof.clear()
        self.go_to(0)
        self.result.clear()

    def open_editor(self, *, copy=False):
        url = QUrl(self.server.text().strip())
        if url.scheme() != "https" or not url.host() or url.userInfo() or url.hasQuery() or url.hasFragment():
            self.result.setText("Prüfen Sie die HTTPS-Adresse des Verwaltungsdienstes in Schritt 1.")
            return
        url.setPath(url.path().rstrip("/") + "/editor/managed")
        if copy:
            QGuiApplication.clipboard().setText(url.toString())
            message = "Link kopiert. Fügen Sie ihn in einem privaten Browserfenster ein."
        elif QDesktopServices.openUrl(url):
            message = "Bei HTTP 403 kopieren Sie den Editor-Link und öffnen ihn in einem neuen privaten Browserfenster."
        else:
            message = "Der Browser konnte nicht geöffnet werden. Kopieren Sie den Editor-Link."
        account = "im Pilotnetz mit eyb-editor" if url.host() == "192.168.51.50" else "mit Ihrem Inhaltskonto"
        self.result.setText(f"{message} Melden Sie sich {account} an. Geben Sie das Schild für die ausgewählte Beamline frei und kehren Sie zur Aktivierung zurück.")

    def fetch_proof(self):
        self.read_usb("proof")

    def delivery_base(self, firmware):
        base = self.server.text().strip().rstrip("/")
        url = urlsplit(base)
        origin = f"{url.scheme}://{url.netloc}"
        panel_origin = firmware.get("managedOrigin")
        if base == "https://192.168.51.50:8443/panel-management" and panel_origin == "https://eYellowboard.local:8443":
            return panel_origin + "/panel-management"
        if url.scheme == "https" and panel_origin == origin:
            return base
        reported = panel_origin or "keine Adresse"
        self.result.setText(f"Panel meldet {reported}, Werkstatt verwendet {origin}. "
                            "Öffnen Sie im Hauptfenster „Firmware“, prüfen und übertragen Sie das passende verwaltete Image. "
                            "Danach USB verbinden und den Schritt erneut starten.")
        return None

    def clear_saved_selection(self, *_):
        self.resume_panel = None

    def remember_panel(self, *_):
        panel = self.label_id.text().strip()
        item = self.orders.currentData()
        if self.preferences is None or self.demo or not re.fullmatch(r"[A-Za-z0-9_-]{1,40}", panel):
            return
        # Remember a scanned ID even before a work order or connection is available.
        self.preferences.setValue("workshop/lastPanel", panel)
        if self.saved_panels.findText(panel) < 0:
            self.saved_panels.addItem(panel)
        self.saved_panels.setCurrentText(panel)
        profile = self.profile(panel)
        if not profile:
            profile = {"server": "", "user": "", "order": None, "list": "", "proof": ""}
        base = QUrl(self.server.text().strip())
        valid_server = (base.scheme() == "https" and base.host() and not base.userInfo()
                        and not base.hasQuery() and not base.hasFragment())
        if valid_server and (item or not profile["order"]):
            profile.update(server=self.server.text().strip(), user=self.user.text(), list=self.list_path)
            if item:
                profile.update(order=item["order"], proof=self.proof.text())
        self.preferences.setValue(f"workshop/panels/{panel}/profile", json.dumps(profile))

    def profile(self, panel):
        if self.preferences is None or not re.fullmatch(r"[A-Za-z0-9_-]{1,40}", panel):
            return {}
        try:
            profile = json.loads(self.preferences.value(f"workshop/panels/{panel}/profile", "{}"))
            if isinstance(profile, dict) and all(isinstance(profile.get(key), str) for key in ("server", "user", "proof", "list")):
                return profile
            return {}
        except (ValueError, TypeError):
            return {}

    def restore_proof(self, panel):
        profile = self.profile(panel.strip())
        item = self.orders.currentData()
        matches = (item and profile.get("order") == item["order"] and
                   profile.get("server") == self.server.text().strip() and profile.get("user") == self.user.text())
        self.proof.setText(profile.get("proof", "") if matches else "")

    def load_panel(self, panel):
        profile = self.profile(panel)
        if not profile:
            return
        self.saved_panels.setCurrentText(panel)
        self.preferences.setValue("workshop/lastPanel", panel)
        if profile["server"]:
            if profile["server"] != self.server.text().strip() or profile["user"] != self.user.text():
                self.password.clear()
            self.server.setText(profile["server"])
            self.user.setText(profile["user"])
        if not profile["order"]:
            self.resume_panel = None
            self.label_id.setText(panel)
            self.result.setText(f"Panel-ID {panel} geladen. Prüfen Sie das Etikett vor der Inventarisierung.")
            return
        self.list_path = profile.get("list", "")
        self.resume_panel = panel
        if self.select_saved_order():
            self.result.setText(f"Angaben für {panel} geladen. Prüfen Sie das Etikett am angeschlossenen Gerät.")
        else:
            self.orders.setCurrentIndex(-1)
            self.saved_panels.setCurrentText(panel)
            self.label_id.setText(panel)
            self.result.setText(f"{panel} geladen. Werkstattpasswort eingeben und die Arbeitsliste öffnen.")

    def select_saved_order(self):
        panel = self.resume_panel
        if not panel:
            return False
        profile = self.profile(panel)
        for index in range(self.orders.count()):
            item = self.orders.itemData(index)
            if item["order"] == profile.get("order") and item.get("state") in {"new", "existing"}:
                self.orders.setCurrentIndex(index)
                self.label_id.setText(panel)
                self.restore_proof(panel)
                self.saved_panels.setCurrentText(panel)
                self.resume_panel = None
                return True
        return False

    def sync_location(self, _index=None):
        if self.preferences is not None and not self.demo and not self.resume_panel:
            self.preferences.setValue("workshop/lastPanel", "")
        self.saved_panels.setCurrentIndex(0)
        self.label_id.clear()
        self.proof.clear()
        self.pending_credentials = None
        item = self.orders.currentData()
        order = item.get("order", {}) if item else {}
        self.location.setText(order.get("location", ""))
        self.update_context()

    def reset_session(self):
        self.preview_token = ""
        self.orders.clear()
        self.orders.setEnabled(False)
        self.pending_credentials = None
        self.network.deleteLater()
        self.network = QNetworkAccessManager(self)

    def post(self, action, payload, completed, *, access_panel=None):
        base = QUrl(self.server.text().strip())
        if (base.scheme() != "https" or not base.host() or base.userInfo() or base.hasQuery() or
                base.hasFragment() or not self.user.text() or ":" in self.user.text() or not self.password.text()):
            self.result.setText("HTTPS-Dienst, Werkstattkonto und Passwort eingeben.")
            return
        if self.demo or self.inflight is not None:
            return
        route = f"access/{access_panel}/{action}" if access_panel else "workshop/" + action
        base.setPath(base.path().rstrip("/") + "/api/admin/" + route)
        request = QNetworkRequest(base)
        request.setTransferTimeout(20000)
        request.setAttribute(QNetworkRequest.Attribute.RedirectPolicyAttribute,
                             QNetworkRequest.RedirectPolicy.ManualRedirectPolicy)
        credentials = (self.user.text() + ":" + self.password.text()).encode()
        request.setRawHeader(b"Authorization", b"Basic " + base64.b64encode(credentials))
        request.setRawHeader(b"X-Panel-Admin", b"1")
        request.setRawHeader(b"Content-Type", b"application/json")
        reply = self.network.post(request, json.dumps(payload).encode())
        self.inflight = reply
        self.result.setText("Anfrage gesendet. Warte auf die Antwort des Verwaltungsdienstes.")
        self.form.setEnabled(False)

        def finished():
            self.inflight = None
            self.form.setEnabled(True)
            try:
                status = reply.attribute(QNetworkRequest.Attribute.HttpStatusCodeAttribute)
                if status != 200:
                    if status is None:
                        self.result.setText("Verbindung zum Verwaltungsdienst fehlgeschlagen. " + reply.errorString() +
                                            " Prüfen Sie die HTTPS-Adresse, die Netzwerkverbindung und das Zertifikat.")
                        return
                    try:
                        detail = json.loads(bytes(reply.readAll())).get("message")
                    except (ValueError, AttributeError):
                        detail = None
                    hints = {401: "Prüfen Sie Werkstattkonto und Passwort.",
                             403: "Verwenden Sie ein Werkstattkonto mit der Rolle panel-admin.",
                             404: "Prüfen Sie die Dienstadresse einschließlich /panel-management.",
                             503: "Der Verwaltungsdienst ist nicht verfügbar. Prüfen Sie Tomcat und die Datenbank."}
                    fallback = {"apply": "Öffnen Sie die Arbeitsliste erneut und prüfen Sie unbekannte Beamline-IDs.",
                                "reserve": "Prüfen Sie die Übernahme des Auftrags und die USB-Inventarisierung.",
                                "issue": "Prüfen Sie, ob das Gerätekonto bereits eingerichtet ist.",
                                "rotate": "Prüfen Sie, ob ein Gerätekonto besteht und ein Schlüsselwechsel offen ist."}
                    hint = hints.get(status, fallback.get(action, reply.errorString()))
                    self.result.setText(f"HTTP {status} · {detail if isinstance(detail, str) and detail else hint}")
                    return
                completed(json.loads(bytes(reply.readAll())))
            except (KeyError, ValueError, TypeError):
                self.result.setText("Die Antwort des Verwaltungsdienstes ist ungültig.")
            finally:
                reply.deleteLater()
        reply.finished.connect(finished)

    def preview(self):
        filename, _ = QFileDialog.getOpenFileName(self, "Arbeitsliste", self.list_path, "Arbeitslisten (*.csv *.json)")
        if not filename:
            return
        try:
            path = Path(filename)
            if path.stat().st_size > 65536:
                raise ValueError("Die Arbeitsliste überschreitet 64 KiB.")
            with path.open(encoding="utf-8-sig", newline="") as stream:
                entries = list(csv.DictReader(stream)) if path.suffix.lower() == ".csv" else json.load(stream)["orders"]
            if not entries or any(set(item) != {"beamline", "location", "model"} for item in entries):
                raise ValueError("Erwartete Spalten: beamline, location, model.")
        except (OSError, ValueError, KeyError, TypeError) as error:
            self.result.setText(str(error))
            return
        if self.preferences is not None and self.orders.currentData() and self.label_id.text().strip():
            self.remember_panel()
            self.resume_panel = self.label_id.text().strip()
        self.orders.clear()
        self.orders.setEnabled(False)
        self.preview_token = ""

        def display(data):
            self.go_to(1)
            self.list_path = filename
            self.preview_token = data["token"]
            for item in data["orders"]:
                order = item["order"]
                self.orders.addItem(f"{order['beamline']} · {order['location']} · {order['model']}", item)
            self.orders.setEnabled(self.orders.count() > 0)
            if self.orders.count():
                self.orders.setCurrentIndex(0)
            states = {"existing": "Auftrag vorhanden", "new": "Neuer Auftrag · Vorschau übernehmen",
                      "unknown": "Unbekannte Beamline · Katalog-ID in der Arbeitsliste prüfen",
                      "conflict": "Abweichung · Standort und Modell mit dem Register abgleichen"}
            self.result.setText("\n".join(f"{item['order']['beamline']}: {states[item['state']]}" +
                                          (f" · belegt mit {item['activePanel']}" if item.get("activePanel") else "")
                                          for item in data["orders"]))
            if self.resume_panel and not self.select_saved_order():
                if self.preferences is not None:
                    self.preferences.setValue("workshop/lastPanel", "")
                self.result.setText(self.result.text() + "\nDer gespeicherte Auftrag fehlt oder weicht ab. Auftrag auswählen und Etikett erneut scannen.")
                self.resume_panel = None
        self.post("preview", {"orders": entries}, display)

    def apply(self):
        if not self.preview_token:
            self.result.setText("Zuerst die Arbeitsliste öffnen und die Vorschau prüfen.")
            return
        def applied(_):
            self.preview_token = ""
            next_step = ("Etikett am angeschlossenen Panel prüfen und „USB-Gerät inventarisieren“ wählen."
                         if self.label_id.text().strip() else
                         "Panel-ID vom Etikett eingeben und „USB-Gerät inventarisieren“ wählen.")
            self.go_to(2)
            self.result.setText(f"Arbeitsliste übernommen. {next_step}")
        self.post("apply", {"token": self.preview_token}, applied)

    def panel_id(self):
        panel = self.label_id.text().strip()
        if re.fullmatch(r"[A-Za-z0-9_-]{1,40}", panel):
            return panel
        self.result.setText("Die öffentliche Panel-ID vom QR-Etikett einlesen.")
        return None

    def read_usb(self, action):
        panel = self.panel_id()
        order = self.orders.currentData()
        if not panel:
            return
        if action != "inventory" and not order:
            self.result.setText("Zuerst den Auftrag aus der Arbeitsliste auswählen.")
            return
        state = self.controller.state
        if (action == "inventory" and state in {"opening", "waiting", "sleeping", "updating", "busy"}
                and self.controller.worker is not None):
            self.inventory_worker = self.controller.worker
            self.form.setEnabled(False)
            self.cancel_wait.show()
            self.show_inventory_wait(state)
            return
        if state == "disconnected":
            self.result.setText("USB-Port auswählen, „Verbinden“ klicken und den Werkstattschritt erneut starten.")
            return
        if state == "sleeping":
            self.result.setText("Das Panel schläft. Drücken Sie kurz den großen Reset-Knopf am Panel. Bei „USB-Konsole bereit“ diesen Schritt erneut starten.")
            return
        if state != "ready" or not self.controller.request("DIAG"):
            self.result.setText("Bei „USB-Konsole bereit“ den Werkstattschritt erneut anklicken.")
            return
        self.remember_panel()
        self.waiting_for_usb = (action, panel, order)
        self.form.setEnabled(False)
        self.result.setText("Gerätekennung wird am Werkstattport ausgelesen.")

    def show_inventory_wait(self, state):
        hint = {
            "sleeping": "Das Panel schläft. Zum sofortigen Aufwecken den großen Reset-Knopf am Panel kurz drücken.",
            "updating": "Bildzyklus läuft. Bildaufbau abwarten und USB verbunden lassen.",
            "busy": "Ein anderer USB-Befehl läuft.",
        }.get(state, "USB verbunden lassen und die Meldung „USB-Konsole bereit“ abwarten.")
        self.result.setText("Inventarisierung vorgemerkt. " + hint)

    def cancel_inventory_wait(self):
        self.inventory_worker = None
        self.cancel_wait.hide()
        self.form.setEnabled(True)
        self.result.setText("Vormerkung aufgehoben. Für einen neuen Versuch „USB-Gerät inventarisieren“ wählen.")

    def start_queued_inventory(self):
        if self.inventory_worker is None or self.controller.state != "ready":
            return
        if self.inventory_worker is not self.controller.worker:
            self.cancel_inventory_wait()
            return
        self.inventory_worker = None
        self.cancel_wait.hide()
        self.form.setEnabled(True)
        self.read_usb("inventory")

    def usb_state_changed(self, state, message):
        self.update_usb_controls(message)
        if self.proof_request and state in {"waiting", "bootloader", "disconnected", "sleeping"}:
            self.proof_request = False
            self.form.setEnabled(True)
            self.result.setText("USB-Bestätigung fehlt. Prüfen Sie zuerst das Display.")
        if self.inventory_worker is not None:
            if state in {"disconnected", "bootloader"} or self.inventory_worker is not self.controller.worker:
                self.cancel_inventory_wait()
            elif state == "ready":
                # Let the controller deliver any preceding command's reply first.
                QTimer.singleShot(0, self.start_queued_inventory)
            else:
                self.show_inventory_wait(state)
            return
        if state not in {"disconnected", "opening", "waiting", "updating", "sleeping", "bootloader"}:
            return
        self.pending_credentials = None
        if self.after_clock is not None:
            self.after_clock = None
            self.form.setEnabled(True)
            self.result.setText("USB-Zeitabgleich unterbrochen. Werkstattzeit erneut übertragen.")
        if self.saving_credentials:
            self.saving_credentials = False
            self.form.setEnabled(True)
            self.result.setText("USB-Bestätigung fehlt. Vor erneutem Schlüsselwechsel den Gerätestand prüfen.")
        if self.waiting_for_usb:
            self.waiting_for_usb = None
            self.form.setEnabled(True)
            self.result.setText("USB-Lesung unterbrochen. Gerät erneut verbinden und Auftrag wieder öffnen.")

    def set_clock(self, resume=None):
        if self.controller.state != "ready" or not self.controller.request(f"CLOCK SET {int(time.time())}"):
            self.result.setText("Verwaltetes Panel über USB verbinden und auf Gerätebereitschaft warten.")
            return
        self.after_clock = resume or ()
        self.form.setEnabled(False)

    def usb_reply(self, data):
        if self.proof_request and data.get("command") == "RUN":
            self.proof_request = False
            self.form.setEnabled(True)
            self.result.setText("Bildzyklus gestartet. Weitergehen, sobald der Code am Panel sichtbar ist.")
        if self.after_clock is not None and data.get("command") == "CLOCK SET":
            resume = self.after_clock
            self.after_clock = None
            self.form.setEnabled(True)
            self.result.setText("Gerätezeit mit der Werkstattuhr abgeglichen.")
            if resume and self.controller.request("DIAG"):
                self.waiting_for_usb = resume
                self.form.setEnabled(False)
            return
        if self.saving_credentials and data.get("command") == "CONFIG SET":
            self.saving_credentials = False
            self.form.setEnabled(True)
            if data.get("saved") is not True:
                self.result.setText("Speicherung vom Panel nicht bestätigt. Gespeicherte Einstellungen zuerst auslesen.")
                return
            self.go_to(5)
            self.result.setText("Gerätekonto und persönliche Dienst-URLs über USB gespeichert.")
        if not self.waiting_for_usb or data.get("command") != "DIAG":
            return
        action, panel, item = self.waiting_for_usb
        self.waiting_for_usb = None
        self.form.setEnabled(True)
        fw = data.get("firmware", {})
        display = data.get("display", {})
        model = {(1600, 1200): "epd13", (800, 480): "epd7"}.get((display.get("physicalWidth"), display.get("physicalHeight")))
        if not data.get("ok") or not model or not fw.get("deviceId") or not fw.get("version"):
            self.result.setText("Unvollständige Gerätekennung in der USB-Diagnose.")
            return
        self.delivery_needs_clock = fw.get("managedClockRequired") is not False
        self.update_clock_button()
        payload = dict(panel=panel, hardware=fw["deviceId"], model=model)
        if action == "proof":
            base = self.delivery_base(fw)
            if not base:
                return
            config = data.get("config", {})
            if (fw["deviceId"] != self.reserved_hardware or config.get("httpAuthUser") != panel
                    or not config.get("httpAuthPasswordSet") or config.get("downloadUrl") != base + "/api/panel/me/image"
                    or config.get("settingsUrl") != base + "/api/panel/me/settings" or not config.get("requireImageDigest")
                    or config.get("imageMode") != 1):
                self.result.setText("USB-Gerät oder gespeicherter Bildzugang passen nicht zur Reservierung. Etikett prüfen und über „Zurück“ das Gerätekonto einrichten.")
                return
            if not config.get("wifiSsid"):
                self.result.setText("Das Panel hat kein WLAN gespeichert. Öffnen Sie im Hauptfenster „Einstellungen“, lesen Sie die Werte und speichern Sie das Panel-WLAN.")
                return
            if self.delivery_needs_clock and fw.get("clockTrusted") is False:
                self.result.setText("Dem Panel fehlt die Werkstattzeit. Gehen Sie zurück und wählen Sie „Werkstattzeit über USB übertragen“. Danach den Bildabruf wiederholen.")
                return
            if self.controller.request("RUN"):
                self.proof_request = True
                self.form.setEnabled(False)
                self.result.setText("Bildabruf angefordert. Warte auf die USB-Bestätigung.")
            else:
                self.result.setText("USB belegt. Bei bereiter Konsole den Abruf erneut starten.")
            return
        if action == "write_credentials":
            credentials = self.pending_credentials
            self.pending_credentials = None
            if not credentials or credentials[0] != fw["deviceId"] or credentials[1] != panel:
                self.result.setText("Das Gerät am USB-Port hat gewechselt. Zugang erneut vorbereiten.")
                return
            _, _, values = credentials
            base = self.delivery_base(fw)
            if not base or values["downloadUrl"] != base + "/api/panel/me/image":
                self.result.setText("Vertrauensprofil vor der Übergabe geändert. Gerät und Zugang prüfen.")
                return
            try:
                command = make_config_command(values)
            except ValueError as error:
                self.result.setText(str(error))
                return
            self.saving_credentials = self.controller.request(command)
            self.form.setEnabled(not self.saving_credentials)
            if not self.saving_credentials:
                self.result.setText("USB-Schreiben konnte nicht gestartet werden.")
            return
        if action in {"issue", "rotate", "issue_after_clock", "rotate_after_clock"}:
            base = self.delivery_base(fw)
            if not base:
                return
            if self.delivery_needs_clock and fw.get("clockTrusted") is False:
                if action.endswith("_after_clock"):
                    self.result.setText("Die USB-Diagnose bestätigt die Werkstattzeit noch nicht.")
                else:
                    self.set_clock((action + "_after_clock", panel, item))
                return
            action = action.removesuffix("_after_clock")
            values = dict(downloadUrl=base + "/api/panel/me/image", settingsUrl=base + "/api/panel/me/settings",
                          imageMode=1, requireImageDigest=True, httpAuthUser=panel)
            try:
                make_config_command(values)
            except ValueError as error:
                self.result.setText(str(error))
                return
            worker = self.controller.worker
            def issued(result):
                if self.controller.worker is not worker or self.controller.state != "ready" or result["username"] != panel:
                    self.result.setText("USB-Gerät gewechselt. Ausgabe prüfen und Zugang erneut vorbereiten.")
                    return
                values["httpAuthPassword"] = result["password"]
                self.pending_credentials = (fw["deviceId"], panel, values)
                if not self.controller.request("DIAG"):
                    self.pending_credentials = None
                    self.result.setText("USB-Diagnose zur Schlüsselübergabe fehlgeschlagen.")
                    return
                self.waiting_for_usb = ("write_credentials", panel, item)
                self.form.setEnabled(False)
            def reserved(_):
                if self.controller.worker is worker and self.controller.state == "ready":
                    self.post(action, {}, issued, access_panel=panel)
                else:
                    self.result.setText("USB-Verbindung prüfen und die Reservierung erneut öffnen.")
            self.post("reserve", dict(payload, beamline=item["order"]["beamline"],
                                      previousPanel=item.get("activePanel")), reserved)
            return
        if action == "inventory":
            payload["firmware"] = fw["version"]
            if item:
                payload["beamline"] = item["order"]["beamline"]
        else:
            payload.update(beamline=item["order"]["beamline"], previousPanel=item.get("activePanel"))
        def recorded(result):
            if action == "inventory":
                self.go_to(3)
                self.result.setText(f"{panel} mit USB-Kennung {fw['deviceId']} inventarisiert.")
            else:
                self.reserved_hardware = fw["deviceId"]
                self.go_to(4)
                self.result.setText(f"{panel} für {result['beamline']} am Standort {result['location']} reserviert.")
        self.post(action, payload, recorded)

    def activate(self):
        panel, item = self.panel_id(), self.orders.currentData()
        if not panel:
            return
        if not item:
            self.result.setText("Wählen Sie den Auftrag für den Montageort aus.")
            return
        if not re.fullmatch("[0-9]{6}", self.proof.text()):
            self.result.setText("Geben Sie die sechs Ziffern vom Prüfschild des montierten Panels ein.")
            return
        previous = item.get("activePanel")
        replacement = f" Das bisherige Gerät {previous} wird dabei gesperrt." if previous else ""
        confirmation = (f"Ist {panel} an {self.location.text()} für {item['order']['beamline']} montiert?"
                        f"{replacement} Jetzt aktivieren?")
        if QMessageBox.question(self.dialog, "Standort aktivieren", confirmation,
                                QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
                                QMessageBox.StandardButton.No) != QMessageBox.StandardButton.Yes:
            return
        def activated(_):
            self.proof.clear()
            self.remember_panel()
            self.go_to(7)
            self.result.setText(f"{panel} am Standort aktiviert.")

        self.post("activate", dict(panel=panel, beamline=item["order"]["beamline"], location=self.location.text().strip(),
                                   code=self.proof.text()), activated)

    def cancel(self):
        panel, item = self.panel_id(), self.orders.currentData()
        if panel and item and QMessageBox.question(self.dialog, "Reservierung aufheben",
                 f"Reservierung für {panel} und {item['order']['beamline']} aufheben?") == QMessageBox.StandardButton.Yes:
            def cancelled(_):
                self.proof.clear()
                self.remember_panel()
                self.go_to(3)
                self.result.setText("Reservierung aufgehoben.")

            self.post("cancel", dict(panel=panel, beamline=item["order"]["beamline"]),
                      cancelled)
