# Firmware — Pulseira SOS (Arduino Uno R3 + HC-06)

Firmware embarcado desenvolvido em C++ (Arduino) para o protótipo da **Pulseira SOS**. O microcontrolador gerencia o acionamento físico de emergência, fornece retorno visual e tátil ao usuário e comunica-se com o aplicativo Android via **Bluetooth Classic SPP (RFCOMM)** utilizando o módulo **HC-06**.

> **Escopo arquitetural:** a pulseira atua exclusivamente como gatilho confiável e interface de feedback. Nenhuma coordenada geográfica é coletada ou transmitida pelo firmware — a captura de GPS em tempo real, persistência local e disparo de alertas ficam sob responsabilidade do aplicativo Android e do backend.

---

## Principais Funcionalidades

* **Arquitetura 100% não-bloqueante:** temporização baseada em `millis()` (sem uso de `delay()`), mantendo a leitura do botão, da porta Bluetooth e da porta USB responsivas simultaneamente.
* **Proteção contra acionamento acidental:** filtro de *debounce* por software (`50 ms`), exigência de pressão contínua por **2 segundos** para ativar ou cancelar o alerta e checagem *fail-safe* no boot caso a entrada inicie em `LOW`.
* **Máquina de Estados Finitos (FSM):** fluxo determinístico com três estados (`EM_ESPERA`, `SOS_ATIVO` e `SOS_CONFIRMADO`).
* **Entrega confiável com confirmação (ACK):** reenvio automático do mesmo `event_id` a cada **5 segundos** até receber o `ACK` correlacionado do aplicativo (`LOCAL_PERSISTED` ou `DUPLICATE_PERSISTED`), permitindo deduplicação segura.
* **Comunicação serial desacoplada:** `SoftwareSerial` dedicada ao HC-06 nos pinos `10` e `11`, mantendo a porta `Serial` (USB) livre para gravação, logs e comandos de teste.
* **Gestão segura de memória (SRAM):** buffers estáticos de `char`, `snprintf`/`strcmp` e macro `F()` (PROGMEM), evitando fragmentação de memória associada à classe `String`.

---

## Componentes Utilizados

| Referência | Qtd. | Componente | Função no circuito |
| :--- | :---: | :--- | :--- |
| `U1` | 1 | Arduino Uno R3 | Microcontrolador principal |
| `BT1` | 1 | Módulo Bluetooth HC-06 | Enlace Bluetooth Classic SPP (`9600 bps`) |
| `S1` | 1 | Botão (*pushbutton*) | Acionamento e cancelamento manual do SOS |
| `D1` | 1 | LED vermelho | Feedback visual de pré-acionamento e estado |
| `R1` | 1 | Resistor 220 Ω | Limitação de corrente do LED |
| `M1` | 1 | Motor de vibração | Feedback tátil (acionado via PWM) |
| `T1` | 1 | Transistor NPN (BJT) | Chaveamento de corrente para o motor |
| `R2` | 1 | Resistor 1 kΩ | Limitação de corrente na base do transistor |
| `R3` / `R4` | 1 / 1 | Resistores 1 kΩ e 2 kΩ | Divisor de tensão 5 V → 3,3 V no pino `RXD` do HC-06 |
| — | 1 | Placa de ensaio pequena | Montagem e interconexão do protótipo |

*(Recomendado na montagem física definitiva: adicionar um diodo flyback, como `1N4007`, em paralelo reverso com o motor `M1` para proteção do transistor contra picos indutivos.)*

---

## Pinagem (Arduino Uno R3)

| Pino Arduino | Constante no código | Conexão física | Observação |
| :---: | :--- | :--- | :--- |
| `2` | `PINO_BOTAO` | Terminal do botão `S1` (outro lado no `GND`) | Configurado com `INPUT_PULLUP` interno |
| `8` | `PINO_LED` | Ânodo do LED `D1` via resistor `R1` (220 Ω) | Cátodo conectado ao `GND` |
| `~9` (PWM) | `PINO_MOTOR` | Base do transistor `T1` via resistor `R2` (1 kΩ) | Emissor no `GND`; motor entre `5V` e Coletor |
| `10` | `PINO_BT_RX` | Pino `TXD` do HC-06 | Ligação direta |
| `11` | `PINO_BT_TX` | Pino `RXD` do HC-06 | Passar pelo divisor de tensão (`1 kΩ` + `2 kΩ`) |

---

## Máquina de Estados

| Estado no firmware | Campo `state` (JSON) | LED (Pino `8`) | Motor PWM (Pino `~9`) | Comunicação Bluetooth |
| :--- | :--- | :--- | :--- | :--- |
| `EM_ESPERA` | `IDLE` | Apagado (acende fixo enquanto segura o botão) | Desligado (`0`) | Envia `DEVICE_STATUS` a cada `15 s` |
| `SOS_ATIVO` | `SOS_ACTIVE` | Pisca rápido (`200 ms`) | Pulsa forte (`PWM 220`, ciclo `400 ms`) | Envia `SOS_TRIGGER` imediatamente e reenvia a cada `5 s` |
| `SOS_CONFIRMADO` | `SOS_CONFIRMED` | Pisca lento (`1000 ms`) | 2 pulsos curtos (`PWM 180`) de confirmação e silencia | Envia `DEVICE_STATUS` ao confirmar recebimento do `ACK` |

---

## Protocolo de Comunicação (SPP / JSON)

* **Transporte:** Bluetooth Classic SPP (UUID padrão `00001101-0000-1000-8000-00805F9B34FB`), UART a `9600 bps` (8N1).
* **Enquadramento:** JSON UTF-8 plano em linha única, delimitado por `LF` (`\n` / `0x0A`), sem quebras de linha internas (limite máximo de `256` bytes por quadro).
* **Identificador lógico (`device_id`):** derivado deterministicamente do endereço MAC do HC-06 no formato `PULSEIRA-<MAC_MAIÚSCULO_SEM_DOIS_PONTOS>`.
  * Módulo atual (`00:25:04:00:28:4B`) → `"PULSEIRA-00250400284B"`.

### Mensagens enviadas pela pulseira (Arduino → Android)

**Disparo de emergência (`SOS_TRIGGER`):**
```json
{"protocol_version":1,"message_type":"SOS_TRIGGER","device_id":"PULSEIRA-00250400284B","event_id":"SOS-1-52349","sequence":1}
```

**Status operacional (`DEVICE_STATUS`):**
```json
{"protocol_version":1,"message_type":"DEVICE_STATUS","device_id":"PULSEIRA-00250400284B","state":"IDLE","firmware_version":"1.0.0"}
```

### Mensagem recebida pela pulseira (Android → Arduino)

**Confirmação de persistência local (`ACK`):**
```json
{"protocol_version":1,"message_type":"ACK","event_id":"SOS-1-52349","ack_status":"LOCAL_PERSISTED"}
```
*(Também aceita `"ack_status":"DUPLICATE_PERSISTED"` para reenvios deduplicados pelo app.)*

---

## Como Configurar e Gravar

1. **Verifique o `DEVICE_ID`:** caso utilize outro módulo HC-06, atualize a constante no topo do sketch com o endereço MAC real do módulo (em maiúsculas e sem `:`):
   ```cpp
   const char DEVICE_ID[] = "PULSEIRA-00250400284B";
   ```
2. **Gravação na Arduino IDE:**
   * Abra o arquivo `.ino` na **Arduino IDE**.
   * Em **Ferramentas → Placa**, selecione **Arduino Uno**.
   * Em **Ferramentas → Porta**, selecione a porta serial correspondente.
   * Clique em **Carregar (Upload)**.
3. **Pareamento com o aplicativo Android:**
   * Pareie o módulo **HC-06** nas configurações de Bluetooth do celular (PIN padrão: `1234` ou `0000`).
   * Conecte à pulseira pela tela de dispositivos do aplicativo **Pulseira SOS**.

---

## Testes e Depuração via Monitor Serial (USB)

Com o Monitor Serial aberto em **9600 bps**, o firmware exibe o tráfego espelhado (`[TX BT]`, `[RX BT]`, `[INFO]`, `[WARN]`) e aceita comandos manuais para testes em bancada ou simulação:

| Comando (USB) | Ação executada |
| :--- | :--- |
| `S` ou `SOS` | Simula o acionamento do SOS e inicia o envio de `SOS_TRIGGER` |
| `A` ou `ACK` | Simula a confirmação de recebimento pelo app (`SOS_CONFIRMADO`) |
| `C` ou `CANCEL` | Cancela o alerta localmente e retorna ao estado `EM_ESPERA` |
| `STATUS` | Força o envio imediato de um quadro `DEVICE_STATUS` |
