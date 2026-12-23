# Changelog

Registro de los cambios funcionales relevantes del proyecto. Las fechas y versiones se agregarán cuando se publiquen revisiones.

## Sin publicar

### Agregado
- Punto de acceso Wi-Fi SoftAP con SSID, contraseña, canal y máximo de estaciones configurables desde ESP-IDF.
- Servidor HTTP que presenta una consola de texto en `http://192.168.4.1`.
- Capa HAL para recibir líneas por UART1 y notificarlas al programa principal mediante callback.
- Recepción UART configurada a 115200 baudios, 8N1, RX en GPIO24 y TX en GPIO23. Cada trama se delimita con `\n`; se admite `\r\n`.
- Envío de tramas UART recibidas a clientes WebSocket conectados en `ws://192.168.4.1/ws`.
- Validación del origen durante el handshake del WebSocket.
- Driver WS2812/NeoPixel en GPIO27 con RMT y control de brillo por UI (0-255); test de arranque. Se eliminó el HAL PWM para LEDs separados.
- Opcion de barrido R->G->B->R: cada transicion dura 5 s y se repite hasta que un color lo detiene; la UI incluye el boton Barrido.
- Controles de color en la página web: los mensajes `LED:<COLOR>:<BRILLO>` por WebSocket ajustan el WS2812 y no se reenvían a UART1.

### Verificado
- El firmware se compiló y se flasheó en la placa ESP32-C5-WROOM-1.
- Se comprobó la recepción de distintas tramas UART y su visualización en la página conectada al SoftAP.
- La página acumula hasta 20 tramas durante la sesión abierta. Al recargar, muestra la trama más reciente, porque el firmware no conserva un historial de tramas para la página.

### Notas
- La compilación revisada ocupaba `0xF7170` bytes de una partición de aplicación de `0x100000` bytes; ESP-IDF indicó aproximadamente 3 % libre. Este valor puede cambiar al modificar el firmware.
- La configuración actual de compilación declara una Flash de 2 MiB. La capacidad física del módulo y el tamaño configurado para el proyecto son datos distintos.
- El LED onboard es un WS2812/NeoPixel en GPIO27; se controla con RMT, no con PWM. El brillo se escala antes de enviar la trama.

