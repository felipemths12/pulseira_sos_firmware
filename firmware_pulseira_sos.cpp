// =========================================================================
// Firmware - Pulseira SOS (Arduino Uno R3 + Bluetooth Classic SPP HC-06)
// MAC HC-06 : 00:25:04:00:28:4B
// DEVICE_ID : PULSEIRA-00250400284B
// =========================================================================

#include <SoftwareSerial.h>
#include <string.h>
#include <stdio.h>

const char DEVICE_ID[]        = "PULSEIRA-00250400284B";
const char FIRMWARE_VERSION[] = "1.0.0";
const uint8_t PROTOCOL_VER    = 1;

const bool USAR_BOTAO_FISICO  = true;

// Mapeamento de pinos
const uint8_t PINO_BOTAO = 2;   // Botão físico (outro terminal no GND)
const uint8_t PINO_LED   = 8;   // LED indicador (resistor 220 ohms)
const uint8_t PINO_MOTOR = 9;   // Motor de vibração (PWM via transistor NPN)
const uint8_t PINO_BT_RX = 10;  // Ligar no TXD do HC-06
const uint8_t PINO_BT_TX = 11;  // Ligar no RXD do HC-06 (via divisor 3,3V)

SoftwareSerial bluetooth(PINO_BT_RX, PINO_BT_TX);

// Parâmetros de tempo e intensidade
const unsigned long TEMPO_DEBOUNCE_MS      = 50;
const unsigned long TEMPO_SEGURAR_MS       = 2000;  // 2s para acionar/cancelar
const unsigned long INTERVALO_REENVIO_MS   = 5000;  // Reenvia SOS até ACK
const unsigned long INTERVALO_STATUS_MS    = 15000; // Heartbeat DEVICE_STATUS em espera
const unsigned long TIMEOUT_CMD_USB_MS     = 50;
const uint8_t PWM_MOTOR_FORTE              = 220;
const uint8_t PWM_MOTOR_CONFIRMACAO        = 180;

// Máquina de estados
enum EstadoSistema {
  EM_ESPERA,
  SOS_ATIVO,
  SOS_CONFIRMADO
};

EstadoSistema estadoAtual = EM_ESPERA;
unsigned long tempoEntradaEstado = 0;
unsigned long ultimoEnvioSOS     = 0;
unsigned long ultimoEnvioStatus  = 0;

// Controle do evento SOS atual (correlacionado com o ACK do Android)
unsigned long sequenciaEvento = 0;
char eventoAtualId[28]        = "";

// Controle do botão físico
int leituraAnteriorBotao          = HIGH;
int estadoEstavelBotao            = HIGH;
unsigned long ultimoTempoDebounce = 0;
unsigned long tempoInicioPressao  = 0;
bool acaoBotaoExecutada           = false;

// Buffers estáticos (evita fragmentação de heap da classe String)
const size_t TAM_TX_BUFFER  = 200;
const size_t TAM_BT_RX_BUF  = 200;
const size_t TAM_USB_RX_BUF = 48;

char txBuffer[TAM_TX_BUFFER];

char btRxBuffer[TAM_BT_RX_BUF];
size_t btRxIndice   = 0;
bool btDescartando  = false;

char usbRxBuffer[TAM_USB_RX_BUF];
size_t usbRxIndice            = 0;
unsigned long usbUltimoByteMs = 0;

// -------------------------------------------------------------------------
// Envio enquadrado por LF ('\n') no HC-06 e espelhado na USB
// -------------------------------------------------------------------------
void enviarQuadroJson(const char* json) {
  Serial.print(F("[TX BT] "));
  Serial.println(json);
  Serial.flush();

  bluetooth.print(json);
  bluetooth.write('\n'); // Delimitador LF (0x0A) exigido pelo SerialFrameDecoder
}

const char* obterNomeEstado() {
  switch (estadoAtual) {
    case EM_ESPERA:      return "IDLE";
    case SOS_ATIVO:      return "SOS_ACTIVE";
    case SOS_CONFIRMADO: return "SOS_CONFIRMED";
    default:             return "IDLE";
  }
}

void enviarSosTrigger() {
  snprintf(
    txBuffer,
    sizeof(txBuffer),
    "{\"protocol_version\":%u,\"message_type\":\"SOS_TRIGGER\",\"device_id\":\"%s\",\"event_id\":\"%s\",\"sequence\":%lu}",
    PROTOCOL_VER,
    DEVICE_ID,
    eventoAtualId,
    sequenciaEvento
  );
  enviarQuadroJson(txBuffer);
}

void enviarDeviceStatus() {
  snprintf(
    txBuffer,
    sizeof(txBuffer),
    "{\"protocol_version\":%u,\"message_type\":\"DEVICE_STATUS\",\"device_id\":\"%s\",\"state\":\"%s\",\"firmware_version\":\"%s\"}",
    PROTOCOL_VER,
    DEVICE_ID,
    obterNomeEstado(),
    FIRMWARE_VERSION
  );
  enviarQuadroJson(txBuffer);
}

// -------------------------------------------------------------------------
// Transições de estado
// -------------------------------------------------------------------------
void ativarSOS(unsigned long agora) {
  if (estadoAtual != EM_ESPERA) return;

  sequenciaEvento++;
  snprintf(eventoAtualId, sizeof(eventoAtualId), "SOS-%lu-%lu", sequenciaEvento, agora);

  estadoAtual = SOS_ATIVO;
  tempoEntradaEstado = agora;
  ultimoEnvioSOS = agora;

  enviarSosTrigger();
}

void confirmarRecebimentoApp(unsigned long agora) {
  if (estadoAtual != SOS_ATIVO) return;

  estadoAtual = SOS_CONFIRMADO;
  tempoEntradaEstado = agora;

  Serial.print(F("[INFO] ACK confirmado pelo app para evento "));
  Serial.println(eventoAtualId);

  enviarDeviceStatus();
}

void cancelarSOS(unsigned long agora) {
  if (estadoAtual == EM_ESPERA) return;

  estadoAtual = EM_ESPERA;
  tempoEntradaEstado = agora;
  ultimoEnvioStatus = agora;
  eventoAtualId[0] = '\0';

  digitalWrite(PINO_LED, LOW);
  analogWrite(PINO_MOTOR, 0);

  Serial.println(F("[INFO] SOS cancelado localmente."));
  enviarDeviceStatus();
}

// -------------------------------------------------------------------------
// Utilitários leves de parsing do JSON ACK recebido do Android
// -------------------------------------------------------------------------
bool verificarProtocoloV1(const char* json) {
  const char* pos = strstr(json, "\"protocol_version\"");
  if (pos == NULL) return false;
  pos += 18;
  while (*pos == ' ' || *pos == '\t') pos++;
  if (*pos != ':') return false;
  pos++;
  while (*pos == ' ' || *pos == '\t') pos++;
  return (*pos == '1' && (*(pos + 1) == ',' || *(pos + 1) == '}' || *(pos + 1) == ' ' || *(pos + 1) == '\t'));
}

bool extrairCampoJsonString(const char* json, const char* chaveComAspas, char* destino, size_t tamDestino) {
  const char* pos = strstr(json, chaveComAspas);
  if (pos == NULL) return false;
  pos += strlen(chaveComAspas);

  while (*pos == ' ' || *pos == '\t') pos++;
  if (*pos != ':') return false;
  pos++;
  while (*pos == ' ' || *pos == '\t') pos++;
  if (*pos != '"') return false;
  pos++;

  size_t i = 0;
  while (*pos != '\0' && *pos != '"' && i < (tamDestino - 1)) {
    if (*pos == '\\' && *(pos + 1) != '\0') {
      pos++;
    }
    destino[i++] = *pos++;
  }
  destino[i] = '\0';
  return (*pos == '"');
}

void processarQuadroBluetooth(const char* json, unsigned long agora) {
  Serial.print(F("[RX BT] "));
  Serial.println(json);

  if (!verificarProtocoloV1(json)) {
    Serial.println(F("[WARN] Quadro BT ignorado: protocol_version != 1."));
    return;
  }

  char msgType[20];
  if (!extrairCampoJsonString(json, "\"message_type\"", msgType, sizeof(msgType))) {
    Serial.println(F("[WARN] Quadro BT ignorado: message_type ausente."));
    return;
  }

  if (strcmp(msgType, "ACK") != 0) {
    Serial.println(F("[WARN] Tipo de mensagem BT nao suportado na entrada."));
    return;
  }

  char ackEventId[32];
  char ackStatus[24];

  if (!extrairCampoJsonString(json, "\"event_id\"", ackEventId, sizeof(ackEventId)) ||
      !extrairCampoJsonString(json, "\"ack_status\"", ackStatus, sizeof(ackStatus))) {
    Serial.println(F("[WARN] ACK incompleto recebido do app."));
    return;
  }

  bool statusValido =
    (strcmp(ackStatus, "LOCAL_PERSISTED") == 0) ||
    (strcmp(ackStatus, "DUPLICATE_PERSISTED") == 0);

  if (!statusValido) {
    Serial.println(F("[WARN] ack_status desconhecido."));
    return;
  }

  if (estadoAtual == SOS_ATIVO && strcmp(ackEventId, eventoAtualId) == 0) {
    confirmarRecebimentoApp(agora);
  } else {
    Serial.println(F("[INFO] ACK recebido fora de SOS_ATIVO ou para outro event_id."));
  }
}

// -------------------------------------------------------------------------
// Leitura do Bluetooth (enquadrada por LF '\n', compatível com SerialFrameEncoder)
// -------------------------------------------------------------------------
void lerBluetooth(unsigned long agora) {
  while (bluetooth.available() > 0) {
    char c = (char)bluetooth.read();

    if (btDescartando) {
      if (c == '\n') {
        btDescartando = false;
      }
      continue;
    }

    if (c == '\r') {
      continue;
    }

    if (c == '\n') {
      if (btRxIndice > 0) {
        btRxBuffer[btRxIndice] = '\0';
        processarQuadroBluetooth(btRxBuffer, agora);
        btRxIndice = 0;
      }
      continue;
    }

    if (btRxIndice < (TAM_BT_RX_BUF - 1)) {
      btRxBuffer[btRxIndice++] = c;
    } else {
      btRxIndice = 0;
      btDescartando = true;
      Serial.println(F("[WARN] Linha BT excedeu limite do buffer; descartando ate proximo LF."));
    }
  }
}

// -------------------------------------------------------------------------
// Comandos de teste pelo Monitor Serial USB (não interferem no HC-06)
// -------------------------------------------------------------------------
void processarComandoUSB(const char* cmd, unsigned long agora) {
  Serial.print(F("[RX USB] "));
  Serial.println(cmd);

  if (strcmp(cmd, "S") == 0 || strcmp(cmd, "SOS") == 0) {
    ativarSOS(agora);
  } else if (strcmp(cmd, "A") == 0 || strcmp(cmd, "ACK") == 0) {
    confirmarRecebimentoApp(agora);
  } else if (strcmp(cmd, "C") == 0 || strcmp(cmd, "CANCEL") == 0) {
    cancelarSOS(agora);
  } else if (strcmp(cmd, "STATUS") == 0) {
    enviarDeviceStatus();
  } else {
    Serial.println(F("[INFO] Comandos USB: SOS/S | ACK/A | CANCEL/C | STATUS"));
  }
}

void lerUSB(unsigned long agora) {
  while (Serial.available() > 0) {
    char c = (char)Serial.read();

    if (c == '\n' || c == '\r') {
      if (usbRxIndice > 0) {
        usbRxBuffer[usbRxIndice] = '\0';
        processarComandoUSB(usbRxBuffer, agora);
        usbRxIndice = 0;
      }
    } else if (c >= 33 && c <= 126) {
      if (c >= 'a' && c <= 'z') {
        c -= 32;
      }
      if (usbRxIndice < (TAM_USB_RX_BUF - 1)) {
        usbRxBuffer[usbRxIndice++] = c;
      }
      usbUltimoByteMs = agora;
    }
  }

  if (usbRxIndice > 0 && (agora - usbUltimoByteMs) >= TIMEOUT_CMD_USB_MS) {
    usbRxBuffer[usbRxIndice] = '\0';
    processarComandoUSB(usbRxBuffer, agora);
    usbRxIndice = 0;
  }
}

// -------------------------------------------------------------------------
// Leitura do botão físico (debounce + segurar por 2 segundos)
// -------------------------------------------------------------------------
void lerBotaoFisico(unsigned long agora) {
  int leituraAtual = digitalRead(PINO_BOTAO);

  if (leituraAtual != leituraAnteriorBotao) {
    ultimoTempoDebounce = agora;
  }

  if ((agora - ultimoTempoDebounce) > TEMPO_DEBOUNCE_MS) {
    if (leituraAtual != estadoEstavelBotao) {
      estadoEstavelBotao = leituraAtual;

      if (estadoEstavelBotao == LOW) {
        tempoInicioPressao = agora;
        acaoBotaoExecutada = false;
      }
    }
  }

  if (estadoEstavelBotao == LOW && !acaoBotaoExecutada) {
    if ((agora - tempoInicioPressao) >= TEMPO_SEGURAR_MS) {
      acaoBotaoExecutada = true;
      if (estadoAtual == EM_ESPERA) {
        ativarSOS(agora);
      } else {
        cancelarSOS(agora);
      }
    }
  }

  leituraAnteriorBotao = leituraAtual;
}

// -------------------------------------------------------------------------
// Controle não-bloqueante do LED (pino 8) e Motor PWM (pino 9)
// -------------------------------------------------------------------------
void atualizarSaidas(unsigned long agora) {
  unsigned long decorrido = agora - tempoEntradaEstado;

  switch (estadoAtual) {
    case EM_ESPERA: {
      bool segurandoBotao = USAR_BOTAO_FISICO && (estadoEstavelBotao == LOW) && !acaoBotaoExecutada;
      digitalWrite(PINO_LED, segurandoBotao ? HIGH : LOW);
      analogWrite(PINO_MOTOR, 0);

      if ((agora - ultimoEnvioStatus) >= INTERVALO_STATUS_MS) {
        ultimoEnvioStatus = agora;
        enviarDeviceStatus();
      }
      break;
    }

    case SOS_ATIVO:
      digitalWrite(PINO_LED, ((decorrido / 200) % 2 == 0) ? HIGH : LOW);
      analogWrite(PINO_MOTOR, ((decorrido / 400) % 2 == 0) ? PWM_MOTOR_FORTE : 0);

      if ((agora - ultimoEnvioSOS) >= INTERVALO_REENVIO_MS) {
        ultimoEnvioSOS = agora;
        enviarSosTrigger();
      }
      break;

    case SOS_CONFIRMADO:
      digitalWrite(PINO_LED, ((decorrido / 1000) % 2 == 0) ? HIGH : LOW);

      if (decorrido < 250) {
        analogWrite(PINO_MOTOR, PWM_MOTOR_CONFIRMACAO);
      } else if (decorrido < 450) {
        analogWrite(PINO_MOTOR, 0);
      } else if (decorrido < 700) {
        analogWrite(PINO_MOTOR, PWM_MOTOR_CONFIRMACAO);
      } else {
        analogWrite(PINO_MOTOR, 0);
      }
      break;
  }
}

void setup() {
  pinMode(PINO_LED, OUTPUT);
  pinMode(PINO_MOTOR, OUTPUT);

  digitalWrite(PINO_LED, LOW);
  analogWrite(PINO_MOTOR, 0);

  Serial.begin(9600);
  bluetooth.begin(9600); // Baud rate padrão de fábrica do HC-06

  Serial.println(F("SYS:READY"));
  Serial.print(F("[INFO] DEVICE_ID configurado: "));
  Serial.println(DEVICE_ID);

  if (USAR_BOTAO_FISICO) {
    pinMode(PINO_BOTAO, INPUT_PULLUP);
    int estadoInicial = digitalRead(PINO_BOTAO);
    leituraAnteriorBotao = estadoInicial;
    estadoEstavelBotao   = estadoInicial;

    if (estadoInicial == LOW) {
      acaoBotaoExecutada = true;
      Serial.println(F("[WARN] PINO_BOTAO iniciou em LOW. Verifique a ligacao fisica."));
    }
  } else {
    Serial.println(F("[INFO] Botao fisico desativado (modo simulacao USB)."));
  }

  Serial.println(F("[INFO] Comandos USB: SOS/S | ACK/A | CANCEL/C | STATUS"));

  ultimoEnvioStatus = millis();
  enviarDeviceStatus();
}

void loop() {
  unsigned long agora = millis();

  if (USAR_BOTAO_FISICO) {
    lerBotaoFisico(agora);
  }

  lerBluetooth(agora);
  lerUSB(agora);
  atualizarSaidas(agora);
}