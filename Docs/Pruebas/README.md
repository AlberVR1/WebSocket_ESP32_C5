# Bitácora de pruebas

Usa esta carpeta para registrar pruebas realizadas con la placa. Anota la fecha, el firmware probado, las conexiones y el resultado observado. No incluyas contraseñas reales ni otros datos sensibles.

## Registro inicial

### SoftAP, página web, WebSocket y UART

- **Resultado:** Correcto, según la prueba manual reportada.
- **Placa:** ESP32-C5-WROOM-1.
- **Wi-Fi:** La placa crea un SoftAP; la página se abre en `http://192.168.4.1`.
- **UART:** UART1 a 115200 baudios, 8N1; RX GPIO24 y TX GPIO23.
- **Formato enviado:** Tramas de texto terminadas en `\n` (también se admite `\r\n`).
- **Observación:** Las nuevas tramas se agregan a la lista mientras la página está abierta. Al recargar, aparece solo la trama más reciente; actualmente no se mantiene un historial en el ESP.
- **Limitación de la prueba:** No se registraron aquí la fecha, la versión exacta del firmware ni el adaptador USB-TTL utilizado.

## Plantilla para nuevas pruebas

Duplica esta sección por cada prueba y completa los campos con datos observados.

### AAAA-MM-DD — Título de la prueba

- **Firmware/commit:**
- **Placa y revisión:**
- **Objetivo:**
- **Configuración:**
- **Conexiones:**
- **Pasos realizados:**
- **Resultado esperado:**
- **Resultado observado:**
- **Estado:** Pendiente / Correcto / Fallido
- **Notas o evidencia:** (nombre de log o imagen adjunta, si aplica)

