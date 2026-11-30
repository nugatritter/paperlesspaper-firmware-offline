"""Open the panel UART without requesting a hardware reset."""
import errno
import sys
import time

import serial


def open_panel_port(connection, port):
    connection.dtr = False
    connection.rts = False
    connection.port = port
    if sys.platform != "darwin":
        connection.open()
        return

    import termios

    for attempt in range(3):
        try:
            connection.open()
            return
        except termios.error as error:
            if error.args[:1] != (errno.EINVAL,):
                raise serial.SerialException(f"{port}: {error}") from error
            if attempt == 2:
                raise serial.SerialException(
                    f"macOS erkennt {port}, aber der USB-Treiber lehnt die Einstellung "
                    f"auf {connection.baudrate} Baud ab (EINVAL). USB-Datenkabel am Panel "
                    "abziehen, mit stabiler Versorgung wieder anschließen und Port neu auswählen."
                ) from error
            # pySerial closes the descriptor when configuration fails.
            time.sleep(0.25)
