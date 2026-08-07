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

DFPlayerMini_Fast soundModule_; // Serial2で接続
bool soundModuleOnline_;
CircularBuffer<int, 10> soundCommandBuffer_; // 停止と再生だけ制御、1=stop、2=play、要素数10はとくに根拠なく決定、あふれた命令は最古のものから破棄されるだけなので要素数を超えても致命には至らない

InputManager bigButton(SWITCH_INPUT_PIN);

char debugStr[100];  // シリアルモニタでデバッグする際のバッファ

void Draw();
void InputCheck();
void PlaySound();

void HeartBeatProcess();
void PopProcess();

void DrawColorOnly();
void DrawHitOrMiss(bool mode); // trueでHIT表示
void DrawQMark();
void DrawBlank();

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

const int scoreStrLen_ = 10;
char scoreStr_[scoreStrLen_];
const int statusStrLen_ = 10;
char statusStr_[statusStrLen_];
const int decodeStrLen_ = 100;
char decodeStr_[decodeStrLen_];
const int messageStrLen_ = 100;
char messageStr_[messageStrLen_];
const int resultStrLen_ = 10;
char resultStr_[resultStrLen_];

hw_timer_t* timer_ = nullptr;
uint32_t timerCount_ = 0;

SoundInfo soundInfo_;

bool sendQueue = false;
bool drawQueue = true; // 描画キューは最初にtrue
bool inputCheckQueue = false;
bool soundQueue = false;
bool heartBeatQueue_ = false;
bool popProcessQueue_ = false;

uint16_t score_ = 0;
bool detailView_ = false; // デフォルトは詳細表示なし

uint8_t colorR_ = 0;
uint8_t colorG_ = 0;
uint8_t colorB_ = 0;

uint8_t result_ = 0;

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

  snprintf(scoreStr_, sizeof(scoreStr_), "%d", score_);
  statusStr_[0] = '\0';
  decodeStr_[0] = '\0';
  messageStr_[0] = '\0';
  resultStr_[0] = '\0';

  // EPSNow関連
  espnow.Initialize(OnDataReceived, OnDataSent);  // 引数は受信用コールバック関数、送信用コールバック関数の順
  espnow.SetControllerMacAddr(controllerAddress);

  //randomSeed(analogRead(0)); // デバッグ用なので毎回同じ乱数列でもOK

  // DFPlayerMini関連
  pinMode(SOUND_BUSY_PIN, INPUT);
  Serial2.begin(9600); // DFPlayerMiniのデフォルトボーレートは9600bps
  if (!soundModule_.begin(Serial2, false))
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
  timer_ = timerBegin(0, getApbFrequency() / 1000000, true); // 1usでカウントアップ
  timerAttachInterrupt(timer_, &onTimer, true);
  timerAlarmWrite(timer_, 1000, true);  // 1000us=1msごとにonTimer関数が呼ばれる
  timerAlarmEnable(timer_);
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

  snprintf(decodeStr_, sizeof(decodeStr_), "zzz");

  if(controllerData.updateFlag == SOUND_UPDATE) // 本当はビット演算の判定にしたいが、今はやっつけ
  {
    soundInfo_.folderNo = controllerData.soundFolderNo;
    soundInfo_.fileNo = controllerData.soundFileNo;
    soundInfo_.vol = controllerData.soundVol;
    soundQueue = true;

    snprintf(decodeStr_, sizeof(decodeStr_), "Sound play, folder:%d, file:%d, vol:%d at %d", soundInfo_.folderNo, soundInfo_.fileNo, soundInfo_.vol, heartBeat_);
    drawQueue = true;
  }

  if(controllerData.updateFlag == COLOR_UPDATE)
  {
    colorR_ = controllerData.led[0];
    colorG_ = controllerData.led[1];
    colorB_ = controllerData.led[2];

    result_ = controllerData.result;

    snprintf(decodeStr_, sizeof(decodeStr_), "Color upd. r:%d, g:%d, b:%d, res.:%d at %d", colorR_, colorG_, colorB_, result_, heartBeat_);
    drawQueue = true;
  }

  //snprintf(messageStr_, sizeof(messageStr_), "Received %d", heartBeat_);
  snprintf(messageStr_, sizeof(messageStr_), "Received %d, %s", heartBeat_, decodeStr_);
  drawQueue = true;
}

void InputCheck()
{
  M5.update(); // 内蔵ボタンもデバッグ用に利用
  bigButton.CheckInput();

  if(bigButton.GetKeyDown())
  {
    deviceData.id = espnow.ID();
    deviceData.sw = 0;
    strncpy(statusStr_, "Pressed", sizeof(statusStr_));
    score_++;
    sendQueue = true;
    drawQueue = true;
  }
  if(bigButton.GetKeyUp())
  {
    deviceData.id = espnow.ID();
    deviceData.sw = 1;
    statusStr_[0] = '\0';
    sendQueue = true;
    drawQueue = true;
  }

  if(M5.BtnA.wasPressed())
  {
    detailView_ = !detailView_;
    drawQueue = true;
  }

  if(M5.BtnB.wasPressed())
  {
    score_ = 0;
    drawQueue = true;
  }

  bigButton.Update();
}

void Draw()
{
  canvas.fillScreen(TFT_BLACK);
  canvas.setTextColor(TFT_WHITE);

  int xOffset;

  // 画面選択
  switch (result_)
  {
  case 0:
    // M5ScreenShow.ColorOnly
    DrawColorOnly();
    break;
  case 1:
    // M5ScreenShow.Hit
    DrawHitOrMiss(true); // trueでHIT表示
    break;
  case 2:
    // M5ScreenShow.Miss
    DrawHitOrMiss(false); // falseでMiss表示
    break;
  case 3:
    // M5ScreenShow.QMark
    DrawQMark();
    break;
  case 4:
    // M5ScreenShow.Blank
    DrawBlank();
    break;
  default:
    // M5ScreenShow.ColorOnlyと同じ
    DrawColorOnly();
    break;
  }

  // ただ線を引く
  if(detailView_)
  {
    canvas.drawLine(0, 60, 320, 60, TFT_WHITE);
    canvas.drawLine(0, 180, 320, 180, TFT_WHITE);
  }

  // Pressed表示 -> ボタンを押している表示
  if(detailView_)
  {
    canvas.setTextColor(TFT_WHITE);
    canvas.setFont(&Font4); // 幅14高さ26
    canvas.setTextSize(2);  // 倍率2
    xOffset = 0;
    canvas.setCursor(xOffset, 9, &Font4);
    canvas.print(statusStr_);
  }

  // メッセージ表示
  if(detailView_)
  {
    canvas.setTextColor(TFT_WHITE);
    canvas.setFont(&Font4); // 幅14高さ26
    canvas.setTextSize(1);  // 倍率1
    xOffset = 0;
    canvas.setCursor(xOffset, 200, &Font4);
    canvas.print(messageStr_);
  }

  // デコードした命令を表示、ヒット表示の場所に表示
  if(detailView_)
  {
    canvas.setTextColor(TFT_WHITE);
    canvas.setFont(&Font0); // 幅6高さ8
    canvas.setTextSize(1);  // 倍率1
    xOffset = 0;
    canvas.setCursor(xOffset, 70, &Font0);
    canvas.print(decodeStr_);
  }

  // デバイス番号表示
  if(detailView_)
  {
    canvas.setTextColor(TFT_WHITE);
    canvas.setFont(&Font0); // 幅6高さ8
    canvas.setTextSize(1);  // 倍率1
    canvas.setCursor(0, 232, &Font0);
    canvas.printf("Grp.%d dev.%d", DEVICE_GROUP ,DEVICE_NUMBER);
  }

  // MAC ADDRESS表示
  if(detailView_)
  {
    canvas.setCursor(0, 0, &Font0);
    canvas.printf(espnow.GetMacAddrChar());
  }

  // ハートビート表示
  if(detailView_)
  {
    canvas.setTextColor(TFT_WHITE);
    canvas.setFont(&Font0); // 幅6高さ8
    canvas.setTextSize(1);  // 倍率1
    canvas.setCursor(290, 232, &Font0);
    canvas.printf("%5d", heartBeat_);
  }
}

void DrawColorOnly()
{
  canvas.fillRect(0, 0, 320, 240, canvas.color888(colorR_, colorG_, colorB_)); // 内部で16ビットカラーに変換されている
}

void DrawHitOrMiss(bool mode)
{
  if(mode)
    strcpy(resultStr_, "Hit!");
  else
    strcpy(resultStr_, "Miss!");

  canvas.fillRect(0, 0, 320, 240, canvas.color888(colorR_, colorG_, colorB_)); // 内部で16ビットカラーに変換されている

  canvas.setTextColor(TFT_WHITE);
  canvas.setFont(&Font4); // 幅14高さ26
  canvas.setTextSize(3);  // 倍率3
  int xOffset = M5.Lcd.width() / 2 - canvas.textWidth(resultStr_) / 2; // センタリング
  canvas.setCursor(xOffset, 100, &Font4);
  canvas.print(resultStr_);
}

void DrawQMark()
{
  strcpy(resultStr_, "?");

  canvas.fillRect(0, 0, 320, 240, canvas.color888(colorR_, colorG_, colorB_)); // 内部で16ビットカラーに変換されている

  canvas.setTextColor(TFT_WHITE);
  canvas.setFont(&Font4); // 幅14高さ26
  canvas.setTextSize(8);  // 倍率8
  int xOffset = M5.Lcd.width() / 2 - canvas.textWidth(resultStr_) / 2; // センタリング
  canvas.setCursor(xOffset, 40, &Font4);
  canvas.print(resultStr_);
}

void DrawBlank()
{
  canvas.fillRect(0, 0, 320, 240, canvas.color888(0, 0, 0)); // 色は無視して黒
}

void PlaySound()
{
  int soundBusyPin = digitalRead(SOUND_BUSY_PIN);
  
  bool result;
  if(soundBusyPin == LOW)
  {
    // 現在再生中の音は停止
    result = soundCommandBuffer_.push(SOUND_STOP_COMMAND);
    if(!result)
      Serial.println("************ buffer full");
  }

  result = soundCommandBuffer_.push(SOUND_VOLUME_COMMAND + soundInfo_.vol);
  if(!result)
    Serial.println("************ buffer full");

  result = soundCommandBuffer_.push(SOUND_PLAY_COMMAND);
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
  if(!soundCommandBuffer_.isEmpty())
  {
    int cmd = soundCommandBuffer_.shift();
    Serial.printf("cmd:%d\r\n", cmd);
    switch(cmd)
    {
      case 1:
        soundModule_.stop();
        Serial.println("  stop.");
        break;
      case 2:
        soundModule_.playFolder(soundInfo_.folderNo, soundInfo_.fileNo);
        Serial.println("  play.\n");
        break;
      default:
        // ボリューム命令
        if(cmd >= 0 && cmd <= 330)
        {
          soundModule_.volume(cmd - SOUND_VOLUME_COMMAND);
          Serial.printf("  vol.%d\r\n", soundInfo_.vol);
        }
        break;
    }
  }
}

void IRAM_ATTR onTimer()
{
  if(timerCount_ % INPUT_CHECK_TIMING == 0)
  {
    inputCheckQueue = true;
  }

  if(timerCount_ % POP_PROCESS_TIMING == 0)
  {
    popProcessQueue_ = true;
  }

  if(timerCount_ % HEART_BEAT_TIMING == 0)
  {
    heartBeatQueue_ = true;
  }

  timerCount_++;
  if(timerCount_ == TIMER_RESET_TIMING) // 60000で1分、3600000で1時間
  {
    timerCount_ = 0;
  }
}
