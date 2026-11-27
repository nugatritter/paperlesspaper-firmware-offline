import json
import unittest
from unittest.mock import patch
from pathlib import Path
from tempfile import TemporaryDirectory

from PySide6.QtCore import QObject, QSettings, Signal
from PySide6.QtWidgets import QApplication, QFileDialog, QMessageBox
from panel_studio.workshop import Workshop


class Console(QObject):
    reply_received = Signal(dict)
    state_changed = Signal(str, str)

    def __init__(self):
        super().__init__()
        self.state = "ready"
        self.worker = object()
        self.requests = []

    def request(self, command):
        self.requests.append(command)
        return True


class WorkshopTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])

    def setUp(self):
        self.console = Console()
        self.page = Workshop(self.console)
        self.addCleanup(self.page.close)
        self.page.server.setText("https://lab.example/app")
        self.page.orders.addItem("BL-01", {"order":{"beamline":"BL-01","location":"A","model":"epd13"}})
        self.page.orders.setCurrentIndex(0)
        self.page.label_id.setText("P-17")
        self.diagnosis = {"command":"DIAG","ok":True,
                          "firmware":{"deviceId":"epd13-test","version":"test","managedOrigin":"https://lab.example"},
                          "display":{"physicalWidth":1600,"physicalHeight":1200}}
        self.calls = []

        def post(action, data, finished, **options):
            self.calls.append((action, data, options))
            if action == "reserve":
                finished({"panel":"P-17","beamline":"BL-01","location":"A"})
            else:
                finished({"username":"P-17","password":"test-device-value"})
        self.page.post = post

    def test_saved_panel_requires_explicit_selection_after_order_change(self):
        first = {"order": {"beamline": "BL-01", "location": "A", "model": "epd13"}, "state": "existing"}
        other = {"order": {"beamline": "BL-02", "location": "B", "model": "epd13"}, "state": "existing"}
        with TemporaryDirectory() as directory:
            path = str(Path(directory) / "prefs.ini")
            settings = QSettings(path, QSettings.Format.IniFormat)
            page = Workshop(self.console, preferences=settings)
            page.server.setText("https://lab.example/app")
            page.user.setText("operator")
            page.password.setText("session-only-secret")
            page.orders.addItem("First", first)
            page.orders.addItem("Other", other)
            page.orders.setCurrentIndex(0)
            page.label_id.setText("P-17")
            page.proof.setText("024680")
            page.remember_panel()
            page.orders.setCurrentIndex(1)
            self.assertEqual((page.label_id.text(), page.proof.text()), ("", ""))
            page.label_id.setText("P-17")
            self.assertEqual(page.proof.text(), "")
            page.close()
            settings.sync()
            self.assertNotIn(b"session-only-secret", Path(path).read_bytes())
            reopened = Workshop(self.console, preferences=QSettings(path, QSettings.Format.IniFormat))
            self.assertEqual(reopened.label_id.text(), "")
            reopened.load_panel("P-17")
            self.assertEqual(reopened.label_id.text(), "P-17")
            self.assertEqual(reopened.saved_panels.currentText(), "P-17")
            self.assertEqual(reopened.password.text(), "")
            self.assertEqual(reopened.user.text(), "operator")
            reopened.orders.addItem("Other", other)
            reopened.orders.addItem("First", first)
            self.assertTrue(reopened.select_saved_order())
            self.assertEqual((reopened.label_id.text(), reopened.location.text(), reopened.proof.text()),
                             ("P-17", "A", "024680"))
            reopened.close()

    def test_scan_before_login_is_available_after_restart(self):
        with TemporaryDirectory() as directory:
            path = str(Path(directory) / "prefs.ini")
            settings = QSettings(path, QSettings.Format.IniFormat)
            first = Workshop(self.console, preferences=settings)
            first.label_id.setText("epd13-test")
            first.label_id.editingFinished.emit()
            settings.sync()
            first.close()
            second = Workshop(self.console, preferences=QSettings(path, QSettings.Format.IniFormat))
            self.assertEqual(second.label_id.text(), "epd13-test")
            self.assertEqual(second.orders.currentIndex(), -1)
            self.assertEqual(second.password.text(), "")
            second.close()

    def test_inventory_waits_through_sleep_and_reads_once_when_ready(self):
        self.console.state = "updating"
        self.page.read_usb("inventory")
        self.assertFalse(self.page.form.isEnabled())
        for state in ("sleeping", "waiting", "ready", "ready"):
            self.console.state = state
            self.console.state_changed.emit(state, "")
        self.assertFalse(self.console.requests)
        self.app.processEvents()
        self.assertEqual(self.console.requests, ["DIAG"])
        self.console.reply_received.emit(self.diagnosis)
        self.assertEqual([call[0] for call in self.calls], ["inventory"])
        self.assertTrue(self.page.form.isEnabled())

    def test_disconnect_cancels_inventory_wait(self):
        self.console.state = "sleeping"
        self.page.read_usb("inventory")
        self.console.state_changed.emit("disconnected", "")
        self.console.worker = object()
        self.console.state = "ready"
        self.console.state_changed.emit("ready", "")
        self.app.processEvents()
        self.assertFalse(self.console.requests)
        self.assertTrue(self.page.form.isEnabled())

    def test_scanned_identity_and_fresh_usb_diagnosis_before_secret_transfer(self):
        self.page.read_usb("issue")
        self.console.reply_received.emit(self.diagnosis)
        self.assertEqual([call[0] for call in self.calls], ["reserve", "issue"])
        self.assertEqual(self.calls[0][1]["hardware"], "epd13-test")
        self.assertEqual(self.console.requests, ["DIAG","DIAG"])
        self.console.reply_received.emit(self.diagnosis)
        values = json.loads(self.console.requests[-1].removeprefix("CONFIG SET "))
        self.assertEqual(values["httpAuthUser"], "P-17")
        self.assertTrue(values["requireImageDigest"])
        self.assertIsNone(self.page.pending_credentials)
        self.assertNotIn(values["httpAuthPassword"], self.page.result.text())
        self.console.reply_received.emit({"command":"CONFIG SET","saved":True})
        self.assertTrue(self.page.form.isEnabled())

    def test_cold_managed_panel_gets_workshop_time_before_credentials(self):
        fw = self.diagnosis["firmware"]
        self.page.read_usb("issue")
        self.console.reply_received.emit({**self.diagnosis, "firmware": {**fw, "clockTrusted": False}})
        self.assertRegex(self.console.requests[-1], r"^CLOCK SET [0-9]{10}$")
        self.assertFalse(self.calls)
        self.console.reply_received.emit({"command": "CLOCK SET", "ok": True})
        self.assertEqual(self.console.requests[-1], "DIAG")
        self.console.reply_received.emit({**self.diagnosis, "firmware": {**fw, "clockTrusted": True}})
        self.assertEqual([call[0] for call in self.calls], ["reserve", "issue"])

    def test_wizard_full_pilot_route_advances_on_acknowledgements(self):
        page = self.page
        page.server.setText("https://192.168.51.50:8443/panel-management")
        page.user.setText("workshop")
        page.password.setText("test-only")
        order = {"beamline": "BL-012", "location": "KMC-1", "model": "epd13"}
        calls = []

        def post(action, data, complete, **options):
            calls.append(action)
            replies = {
                "preview": {"token": "test", "orders": [{"order": order, "state": "existing"}]},
                "reserve": {**order, "panel": "P-17"},
                "issue": {"username": "P-17", "password": "test-only"},
            }
            complete(replies.get(action, {}))
        page.post = post
        page.open_dialog()
        with TemporaryDirectory() as directory:
            worklist = Path(directory) / "orders.csv"
            worklist.write_text("beamline,location,model\nBL-012,KMC-1,epd13")
            with patch.object(QFileDialog, "getOpenFileName", return_value=(str(worklist), "")):
                page.preview()
        self.assertEqual(page.pages.currentIndex(), 1)
        page.apply()
        self.assertEqual(page.pages.currentIndex(), 2)
        page.label_id.setText("P-17")
        diag = {**self.diagnosis, "firmware": {**self.diagnosis["firmware"],
                "managedOrigin": "https://eYellowboard.local:8443", "clockTrusted": False, "managedClockRequired": False}}
        for action, expected in (("inventory", 3), ("reserve", 4)):
            page.read_usb(action)
            self.console.reply_received.emit(diag)
            self.assertEqual(page.pages.currentIndex(), expected)
        page.read_usb("issue")
        self.console.reply_received.emit(diag)
        self.console.reply_received.emit(diag)
        command = json.loads(self.console.requests[-1].removeprefix("CONFIG SET "))
        self.assertEqual(command["downloadUrl"], "https://eYellowboard.local:8443/panel-management/api/panel/me/image")
        self.assertEqual(page.pages.currentIndex(), 4)
        self.console.reply_received.emit({"command":"CONFIG SET", "saved":True})
        self.assertEqual(page.pages.currentIndex(), 5)
        page.fetch_proof()
        self.console.reply_received.emit({**diag, "config": {}})
        self.assertNotIn("RUN", self.console.requests)
        page.fetch_proof()
        self.console.reply_received.emit({**diag,"config":{**command,"httpAuthPasswordSet":True,"wifiSsid":"lab"}})
        self.assertEqual(self.console.requests[-1], "RUN")
        self.console.reply_received.emit({"command":"RUN","ok":True})
        self.assertEqual(page.pages.currentIndex(), 5)
        self.assertFalse(any(cmd.startswith("CLOCK SET") for cmd in self.console.requests))
        page.maintenance.setChecked(True)
        self.assertTrue(page.clock_button.isHidden())
        page.go_to(6)
        page.proof.setText("123456")
        with patch.object(QMessageBox, "question", return_value=QMessageBox.StandardButton.No):
            page.activate()
        self.assertNotIn("activate", calls)
        with patch.object(QMessageBox, "question", return_value=QMessageBox.StandardButton.Yes):
            page.activate()
        self.assertEqual(page.pages.currentIndex(), 7)
        self.assertEqual(page.proof.text(), "")
        page.dialog.close()

    def test_wrong_origin_and_replaced_hardware_stop_transfer(self):
        self.page.read_usb("issue")
        self.console.reply_received.emit({**self.diagnosis,"firmware":{**self.diagnosis["firmware"],"managedOrigin":"https://other.example"}})
        self.assertFalse(self.calls)
        self.page.read_usb("issue")
        self.console.reply_received.emit(self.diagnosis)
        self.console.reply_received.emit({**self.diagnosis,"firmware":{**self.diagnosis["firmware"],"deviceId":"other"}})
        self.assertTrue(all(command == "DIAG" for command in self.console.requests))
        self.assertIsNone(self.page.pending_credentials)
