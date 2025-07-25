// ビルドオプションでDEVICE_GROUP、DEVICE_NUMBERを定義
// DEVICE_GROUPはプログラマーの管理用で動作には使っていない
// DEVICE_NUMBERはESPNow通信に使用、各デバイスごとに異なる値でかぶらないこと

#include <Arduino.h>
#include <M5Stack.h>

#include "ESPNowEz.h"
#include "InputManager.h"

#define LGFX_AUTODETECT
#include <LovyanGFX.hpp>
#include <LGFX_AUTODETECT.hpp>

#include <DFPlayerMini_Fast.h>
#include <CircularBuffer.hpp>

#include "ControllerAddress.h"

// IOピン
#define SOUND_BUSY_PIN G35
#define SWITCH_INPUT_PIN G2

// 各タイミング、TIMER_RESET_TIMINGの約数であること
#define INPUT_CHECK_TIMING 10 // ボタンのチェック間隔
#define POP_PROCESS_TIMING 60 // DFPlayerMiniへ命令を送る間隔
#define HEART_BEAT_TIMING 1000 // ハートビート信号を更新する間隔
#define TIMER_RESET_TIMING 60000 // タイマーをリセットする間隔、1min. = 60000ms

// DFPlayerMini制御キューに入れる命令
// VolumeはSOUND_VOLUME_COMMAND + volの値がキューに保存される
#define SOUND_STOP_COMMAND 1
#define SOUND_PLAY_COMMAND 2
#define SOUND_VOLUME_COMMAND 300

CESPNowEZ espnow(DEVICE_NUMBER); // Deviceは1以上で必ずかぶらないこと、DEVICE_NUMBERはビルドオプションで指定

ESPNOW_Con2DevData controllerData; // コントローラ→デバイスのデータ
ESPNOW_Dev2ConData deviceData; // デバイス→コントローラのデータ、自分のデータだけでOK

static LGFX screen;
static LGFX_Sprite canvas(&screen);

DFPlayerMini_Fast soundModule; // Serial2で接続
bool soundModuleOnline_;
CircularBuffer<int, 10> soundCommandBuffer; // 停止と再生だけ制御、1=stop、2=play、要素数10はとくに根拠なく決定、あふれた命令は最古のものから破棄されるだけなので要素数を超えても致命には至らない

InputManager bigButton(SWITCH_INPUT_PIN);

char debugStr[100];  // シリアルモニタでデバッグする際のバッファ

void Draw();
void InputCheck();
void PlaySound();

void HeartBeatProcess();
void PopProcess();

void OnDataReceived(const uint8_t* mac_addr, const uint8_t* data, int data_len);
void OnDataSent(const uint8_t *mac_addr, esp_now_send_status_t status);
void IRAM_ATTR onTimer();

// DFPlayer miniでの再生時に必要な情報を保持する構造体
typedef struct SoundInfo_
{
  uint8_t folderNo;
  uint8_t fileNo;
  uint8_t vol;
} SoundInfo;

const int scoreStrLen = 10;
char scoreStr[scoreStrLen];
const int statusStrLen = 10;
char statusStr[statusStrLen];
const int decodeStrLen = 100;
char decodeStr[decodeStrLen];
const int messageStrLen = 100;
char messageStr[messageStrLen];

hw_timer_t* timer = nullptr;
uint32_t timerCount = 0;

SoundInfo soundInfo;

bool sendQueue = false;
bool drawQueue = true; // 描画キューは最初にtrue
bool inputCheckQueue = false;
bool soundQueue = false;
bool serialOutQueue = false;
bool heartBeatQueue_ = false;
bool popProcessQueue_ = false;

int score = 0;

uint8_t colorR = 0;
uint8_t colorG = 0;
uint8_t colorB = 0;

uint16_t heartBeat_ = 0;

void setup() {
  // put your setup code here, to run once:
  M5.begin(); // 呼ばないと画面の大きさ等が正しく取得できない
  M5.Power.begin();

  // LCD関連
  screen.init();
  screen.setRotation(1);
  canvas.setColorDepth(8);
  canvas.setTextWrap(false);
  canvas.setTextSize(1);
  canvas.createSprite(screen.width(), screen.height());

  Serial.begin(115200);
  Serial.println(espnow.GetMacAddrChar());

  snprintf(scoreStr, sizeof(scoreStr), "%d", score);
  statusStr[0] = '\0';
  decodeStr[0] = '\0';
  messageStr[0] = '\0';

  // EPSNow関連
  espnow.Initialize(OnDataReceived, OnDataSent);  // 引数は受信用コールバック関数、送信用コールバック関数の順
  espnow.SetControllerMacAddr(controllerAddress);

  //randomSeed(analogRead(0)); // デバッグ用なので毎回同じ乱数列でもOK

  // DFPlayerMini関連
  pinMode(SOUND_BUSY_PIN, INPUT);
  Serial2.begin(9600); // DFPlayerMiniのデフォルトボーレートは9600bps
  if (!soundModule.begin(Serial2, false))
  {
    // ライブラリのドキュメントを読む限り、beginは常にtrueを返しそう
    // すなわちこちらが呼ばれることはなさそう
    Serial.println("Unable to begin:");
    soundModuleOnline_ = false;
  }
  else
  {
    soundModuleOnline_ = true;
  }

  // スイッチ入力
  pinMode(SWITCH_INPUT_PIN, INPUT_PULLUP);

  // タイマー関連
  timer = timerBegin(0, getApbFrequency() / 1000000, true); // 1usでカウントアップ
  timerAttachInterrupt(timer, &onTimer, true);
  timerAlarmWrite(timer, 1000, true);  // 1000us=1msごとにonTimer関数が呼ばれる
  timerAlarmEnable(timer);
}

void loop() {
  // put your main code here, to run repeatedly:
  if(inputCheckQueue)
  {
    inputCheckQueue = false;
    InputCheck();
  }

  if(sendQueue)
  {
    sendQueue = false;
    espnow.Send(&deviceData, sizeof(deviceData));
  }

  if(soundQueue)
  {
    soundQueue = false;
    PlaySound();
  }

  if(heartBeatQueue_)
  {
    heartBeatQueue_ = false;
    HeartBeatProcess();
  }

  if(popProcessQueue_)
  {
    popProcessQueue_ = false;
    PopProcess();  // DFPlayerによる再生・停止キューはここで処理
  }

  if(serialOutQueue)
  {
    serialOutQueue = false;
    snprintf(debugStr, sizeof(debugStr), "%d %d %d", controllerData.led[0],  controllerData.led[1],  controllerData.led[2]);
    Serial.println(debugStr);
  }

  if(drawQueue)
  {
    drawQueue = false;
    Draw();
    canvas.pushSprite(0, 0);
  }
}

void OnDataSent(const uint8_t *mac_addr, esp_now_send_status_t status)
{
  // 送信完了時の処理
}

void OnDataReceived(const uint8_t* mac_addr, const uint8_t* data, int data_len)
{
  // 受信時の処理
  memcpy(&controllerData, data, data_len);

  if(controllerData.updateFlag == SOUND_UPDATE) // 本当はビット演算の判定にしたいが、今はやっつけ
  {
    soundInfo.folderNo = controllerData.soundFolderNo;
    soundInfo.fileNo = controllerData.soundFileNo;
    soundInfo.vol = controllerData.soundVol;
    soundQueue = true;

    snprintf(decodeStr, sizeof(decodeStr), "Sound play, folder:%d, file:%d, vol:%d at %d", soundInfo.folderNo, soundInfo.fileNo, soundInfo.vol, heartBeat_);
    drawQueue = true;
  }

  if(controllerData.updateFlag == COLOR_UPDATE)
  {
    colorR = controllerData.led[0];
    colorG = controllerData.led[1];
    colorB = controllerData.led[2];

    snprintf(decodeStr, sizeof(decodeStr), "Color upd. r:%d, g:%d, b:%d at %d", colorR, colorG, colorB, heartBeat_);
    drawQueue = true;
  }

  snprintf(messageStr, sizeof(messageStr), "Received %d", heartBeat_);
  drawQueue = true;
}

void InputCheck()
{
  bigButton.CheckInput();
  if(bigButton.GetKeyDown())
  {
    deviceData.id = espnow.ID();
    deviceData.sw = 0;
    strncpy(statusStr, "Pressed", sizeof(statusStr));
    score++;
    sendQueue = true;
    drawQueue = true;
  }
  if(bigButton.GetKeyUp())
  {
    deviceData.id = espnow.ID();
    deviceData.sw = 1;
    statusStr[0] = '\0';
    sendQueue = true;
    drawQueue = true;
  }
  bigButton.Update();
}

void Draw()
{
  canvas.fillScreen(canvas.color888(colorR, colorG, colorB));
  canvas.setTextColor(TFT_WHITE);

  // スコア表示
  canvas.setTextColor(TFT_WHITE);
  canvas.setFont(&Font7); // 幅32高さ48
  canvas.setTextSize(1);  // 倍率1
  snprintf(scoreStr, sizeof(scoreStr), "%d", score);
  int xOffset = M5.Lcd.width() - canvas.textWidth(scoreStr); // 右寄せ
  canvas.setCursor(xOffset, 6, &Font7);
  canvas.print(scoreStr);

  canvas.drawLine(0, 60, 320, 60, TFT_WHITE);

  // ヒット表示 -> ボタンを押している表示
  canvas.setTextColor(TFT_WHITE);
  canvas.setFont(&Font4); // 幅14高さ26
  canvas.setTextSize(3);  // 倍率3
  xOffset = M5.Lcd.width() / 2 - canvas.textWidth(statusStr) / 2; // センタリング
  canvas.setCursor(xOffset, 100, &Font4);
  canvas.print(statusStr);

  canvas.drawLine(0, 180, 320, 180, TFT_WHITE);

  // メッセージ表示
  canvas.setTextColor(TFT_WHITE);
  canvas.setFont(&Font4); // 幅14高さ26
  canvas.setTextSize(1);  // 倍率1
  xOffset = 0;
  canvas.setCursor(xOffset, 200, &Font4);
  canvas.print(messageStr);

  // デコードした命令を表示、ヒット表示の場所に表示
  canvas.setTextColor(TFT_WHITE);
  canvas.setFont(&Font0); // 幅6高さ8
  canvas.setTextSize(1);  // 倍率1
  xOffset = 0;
  canvas.setCursor(xOffset, 70, &Font0);
  canvas.print(decodeStr);

  // デバイス番号表示
  canvas.setTextColor(TFT_WHITE);
  canvas.setFont(&Font0); // 幅6高さ8
  canvas.setTextSize(1);  // 倍率1
  canvas.setCursor(0, 232, &Font0);
  canvas.printf("Grp.%d dev.%d", DEVICE_GROUP ,DEVICE_NUMBER);

  // MAC ADDRESS表示
  canvas.setCursor(0, 0, &Font0);
  canvas.printf(espnow.GetMacAddrChar());

  // DFPlayerMini状態表示
  canvas.setCursor(100, 232, &Font0);
  if(soundModuleOnline_)
    canvas.printf("SND.MOD.:Online");
  else
    canvas.printf("SND.MOD.:Offline");

  // ハートビート表示
  canvas.setTextColor(TFT_WHITE);
  canvas.setFont(&Font0); // 幅6高さ8
  canvas.setTextSize(1);  // 倍率1
  canvas.setCursor(290, 232, &Font0);
  canvas.printf("%5d", heartBeat_);
}

void PlaySound()
{
  int soundBusyPin = digitalRead(SOUND_BUSY_PIN);
  
  bool result;
  if(soundBusyPin == LOW)
  {
    // 現在再生中の音は停止
    result = soundCommandBuffer.push(SOUND_STOP_COMMAND);
    if(!result)
      Serial.println("************ buffer full");
  }

  result = soundCommandBuffer.push(SOUND_VOLUME_COMMAND + soundInfo.vol);
  if(!result)
    Serial.println("************ buffer full");

  result = soundCommandBuffer.push(SOUND_PLAY_COMMAND);
  if(!result)
    Serial.println("************ buffer full");

}

void HeartBeatProcess()
{
  heartBeat_++;
  drawQueue = true;
}

void PopProcess()
{
  // DFPlayerによる再生・停止キューはここで処理
  if(!soundCommandBuffer.isEmpty())
  {
    int cmd = soundCommandBuffer.shift();
    Serial.printf("cmd:%d\r\n", cmd);
    switch(cmd)
    {
      case 1:
        soundModule.stop();
        Serial.println("  stop.");
        break;
      case 2:
        soundModule.playFolder(soundInfo.folderNo, soundInfo.fileNo);
        Serial.println("  play.\n");
        break;
      default:
        // ボリューム命令
        if(cmd >= 0 && cmd <= 330)
        {
          soundModule.volume(cmd - SOUND_VOLUME_COMMAND);
          Serial.printf("  vol.%d\r\n", soundInfo.vol);
        }
        break;
    }
  }
}

void IRAM_ATTR onTimer()
{
  if(timerCount % INPUT_CHECK_TIMING == 0)
  {
    inputCheckQueue = true;
  }

  if(timerCount % POP_PROCESS_TIMING == 0)
  {
    popProcessQueue_ = true;
  }

  if(timerCount % HEART_BEAT_TIMING == 0)
  {
    heartBeatQueue_ = true;
  }

  timerCount++;
  if(timerCount == TIMER_RESET_TIMING) // 60000で1分、3600000で1時間
  {
    timerCount = 0;
  }
}
