// ============================================================
//  Сушилка филамента — v11
//  Изменения vs v10.1:
//    - WiFi + веб-интерфейс (порт 80, адаптивный под телефон)
//    - OTA обновление прошивки по воздуху (без USB)
//    - Веб: T1, T2, Tavg, H1, H2, Havg, статус, график
//    - Serial команда: sensors (раздельные показания датчиков)
//    - Вытяжка: каждые 10 мин на 10 сек (было 25 мин / 7 сек)
//    - Убран автостоп по влажности (checkHumidityStop не вызывается)
//    - Улучшен controlHeater(): линейный цикл вместо фиксированных интервалов
// ============================================================

// ========== НАСТРОЙКИ WiFi — см. config.h ==========
#include "config.h"
// ================================================================

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ArduinoOTA.h>
#include <U8g2lib.h>
#include <EncButton.h>
#include <EEPROM.h>
#include <Ticker.h>
#include <Wire.h>
#include "SHT31.h"

ESP8266WebServer webServer(80);

// ========== ДАТЧИКИ ==========
SHT31 sht31_1(0x44);
SHT31 sht31_2(0x45);

// Раздельные показания для веба и Serial
float s1_temp = NAN, s1_hum = NAN;
float s2_temp = NAN, s2_hum = NAN;

// ========== WATCHDOG ==========
Ticker wdtTicker;
volatile bool wdtFlag = false;
void IRAM_ATTR wdtFeed() { wdtFlag = true; }

// ========== EEPROM ==========
#define EEPROM_SIZE        16
#define EEPROM_MAGIC_ADDR  0
#define EEPROM_PROFILE     1
#define EEPROM_TEMP        2
#define EEPROM_TIME        3
#define EEPROM_HUMIDITY    4
#define EEPROM_MAGIC_VAL   0xAD   // v11 — сброс настроек при первом запуске

// ========== ПИНЫ ==========
U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);
EncButton eb(D6, D5, D0);  // CLK, DT, SW

#define PIN_HEATER   D8
#define PIN_FAN      D7
#define PIN_EXHAUST  D4

// ========== КОНСТАНТЫ ==========
#define HARD_LIMIT_TEMP        80
#define TEMP_READY_DELTA        1
#define COOLDOWN_SECONDS      120
#define SLEEP_AFTER_MS      60000
#define FAN_PAUSE_PERCENT      30

// Вытяжной вентилятор
#define EXHAUST_INTERVAL_MS   600000UL   // каждые 10 минут в DRYING
#define EXHAUST_ON_MS          10000UL   // 10 секунд в DRYING
#define EXHAUST_COOLDOWN_MS    30000UL   // 30 секунд в COOLDOWN

// ========== СОСТОЯНИЯ ==========
enum State {
  MENU, SET_TEMP, SET_TIME, SET_HUMIDITY, READY,
  HEATING, DRYING, PAUSED,
  COOLDOWN, DONE, ERROR_STATE, SLEEP
};
State currentState = MENU;

enum StopReason { STOP_NONE, STOP_TIMER, STOP_HUMIDITY_LOW, STOP_HUMIDITY_STABLE };
StopReason stopReason = STOP_NONE;

enum ErrorCode { ERR_NONE, ERR_SENSOR, ERR_OVERHEAT, ERR_NO_HEAT };
ErrorCode currentError = ERR_NONE;

// Forward declarations
void triggerError(ErrorCode err);
void setProfileDefaults();
void eepromSave();
void drawHumidityScreen();
void controlHeater(int percent);
void stopDrying();
void handleEncoder();
void controlLoop();
void setOutputs(int heater, int fan);
void updateDisplay();
void readSensor();
void controlExhaust();
const char* getStateName();

// ========== ПРОФИЛИ ==========
struct Profile {
  const char* name;
  int defaultTemp;
  int minTemp;
  int maxTemp;
  int defaultHours;
};

const Profile profiles[] = {
  {"PLA",    45, 40, 55,  4},
  {"PETG",   60, 50, 70,  5},
  {"ABS",    80, 70, 80,  6},
  {"CUSTOM", 45, 35, 80,  4}
};
const int profileCount = 4;
int currentProfile = 0;

// ========== НАСТРОЙКИ СЕАНСА ==========
int  targetTemp      = 45;
int  targetTimeHours = 4;
int  humidityTarget  = 10;
long remainingSeconds  = 0;
long cooldownSeconds   = COOLDOWN_SECONDS;

// ========== ДАТЧИК ==========
float currentTemp     = 22.0;
float currentHumidity = 55.0;
bool  sensorOk        = true;
bool  sensor1Ok       = false;
bool  sensor2Ok       = false;

// ========== УПРАВЛЕНИЕ ==========
int heaterPercent = 0;
int fanPercent    = 0;

// ========== ИНТЕРВАЛЬНОЕ УПРАВЛЕНИЕ НАГРЕВАТЕЛЕМ ==========
unsigned long heaterCycleStart = 0;
bool heaterState = false;

// ========== ТАЙМЕРЫ ==========
unsigned long doneTime          = 0;
unsigned long noHeatCheckStart  = 0;
float         tempAtNoHeatCheck = 0;
bool          noHeatCheckActive = false;

bool needRedraw        = true;
bool fanCooldownActive = false;
unsigned long fanCooldownEnd = 0;
bool serialOverride    = false;

// ========== ВЫТЯЖНОЙ ВЕНТИЛЯТОР ==========
bool          exhaustOn           = false;
unsigned long exhaustOnStart      = 0;
unsigned long exhaustLastInterval = 0;
bool          exhaustCooldownDone = false;
bool          exhaustManual       = false;  // ручное включение из веба

// ========== WiFi ==========
bool wifiConnected = false;
unsigned long wifiLastCheck = 0;

// ==========================================
// ВЕБ-СТРАНИЦА (PROGMEM)
// ==========================================
const char HTML_PAGE[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="ru">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Сушилка</title>
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{font-family:sans-serif;max-width:480px;margin:0 auto;padding:10px;background:#1a1a2e;color:#eee}
h1{text-align:center;color:#e94560;padding:12px 0;font-size:1.4em}
.state{text-align:center;padding:10px;border-radius:8px;background:#0f3460;margin:8px 0;font-size:1.3em;font-weight:bold;letter-spacing:2px}
.card{background:#16213e;border-radius:10px;padding:12px;margin:8px 0}
.card h2{font-size:0.8em;color:#888;text-transform:uppercase;margin-bottom:8px;letter-spacing:1px}
.row{display:flex;justify-content:space-between;align-items:center;padding:4px 0}
.label{color:#aaa;font-size:0.9em}
.val{font-weight:bold}
.big{font-size:1.6em;color:#e94560}
.on{color:#4caf50}.off{color:#888}
canvas{display:block;width:100%;height:160px;margin-top:6px}
.dot{display:inline-block;width:8px;height:8px;border-radius:50%;margin-right:6px}
.dot-on{background:#4caf50}.dot-off{background:#555}
.legend{display:flex;gap:16px;font-size:0.8em;color:#aaa;margin-top:4px}
select{background:#0f3460;color:#eee;border:1px solid #333;padding:6px 8px;border-radius:6px;width:100%;font-size:1em;margin-top:4px}
.adj{display:flex;align-items:center;gap:10px;margin:6px 0}
.adj button{background:#0f3460;color:#eee;border:none;border-radius:6px;width:40px;height:40px;font-size:1.4em;cursor:pointer;flex-shrink:0}
.adj button:active{background:#e94560}
.adj span{flex:1;text-align:center;font-size:1.2em;font-weight:bold}
.btn{display:block;width:100%;padding:14px;border:none;border-radius:8px;font-size:1.1em;font-weight:bold;cursor:pointer;margin-top:8px;letter-spacing:1px}
.btn:active{opacity:0.8}
.btn-start{background:#4caf50;color:#fff}
.btn-pause{background:#ff9800;color:#fff}
.btn-resume{background:#2196f3;color:#fff}
.btn-stop{background:#e94560;color:#fff}
.btn-row{display:flex;gap:8px}
.btn-row .btn{margin-top:0}
</style>
</head>
<body>
<h1>&#127777; Сушилка v11.1</h1>
<div class="state" id="state">—</div>

<div class="card">
  <h2>Температура</h2>
  <div class="row"><span class="label">Средняя</span><span class="val big" id="temp">—</span></div>
  <div class="row"><span class="label">SHT31 #1</span><span class="val" id="t1">—</span></div>
  <div class="row"><span class="label">SHT31 #2</span><span class="val" id="t2">—</span></div>
  <div class="row"><span class="label">Уставка</span><span class="val" id="target">—</span></div>
</div>

<div class="card">
  <h2>Влажность</h2>
  <div class="row"><span class="label">Средняя</span><span class="val big" id="hum">—</span></div>
  <div class="row"><span class="label">SHT31 #1</span><span class="val" id="h1">—</span></div>
  <div class="row"><span class="label">SHT31 #2</span><span class="val" id="h2">—</span></div>
</div>

<div class="card">
  <h2>Статус</h2>
  <div class="row"><span class="label">Нагреватель</span><span class="val" id="heat">—</span></div>
  <div class="row"><span class="label">Вентилятор</span><span class="val" id="fan">—</span></div>
  <div class="row"><span class="label">Вытяжка</span><span class="val" id="exh">—</span></div>
  <button class="btn" id="exhbtn" onclick="doExhaust()" style="margin-top:6px;background:#0f3460;font-size:0.9em;padding:10px">Включить вытяжку</button>
  <div class="row"><span class="label">Осталось</span><span class="val" id="rem">—</span></div>
</div>

<div class="card">
  <h2>Управление</h2>
  <div id="ctrl">—</div>
</div>

<div class="card">
  <h2>График</h2>
  <canvas id="chart"></canvas>
  <div class="legend">
    <span><span style="color:#e94560">&#9632;</span> Температура C</span>
    <span><span style="color:#4488ff">&#9632;</span> Влажность %</span>
  </div>
</div>

<script>
var tArr=[],hArr=[],tsArr=[],lastState='',lProf=0,lTemp=45,lTime=4,sessionStart=0,recording=false;
var PROF=[{n:'PLA',mn:40,mx:55,dt:45,dh:4},{n:'PETG',mn:50,mx:70,dt:60,dh:5},{n:'ABS',mn:70,mx:80,dt:80,dh:6},{n:'CUSTOM',mn:35,mx:80,dt:45,dh:4}];
function f1(v){return v!=null&&!isNaN(v)?v.toFixed(1):'—'}
function pad(n){return String(n).padStart(2,'0')}
function fmtTime(s){if(s<=0)return'00:00';return pad(Math.floor(s/3600))+':'+pad(Math.floor((s%3600)/60))+':'+pad(s%60)}
function setEl(id,html){var e=document.getElementById(id);if(e)e.innerHTML=html}
function adjTemp(d){lTemp=Math.max(PROF[lProf].mn,Math.min(PROF[lProf].mx,lTemp+d));setEl('ltemp',lTemp+'C');fetch('/api/settemp?temp='+lTemp).catch(function(){});}
function adjTime(d){lTime=Math.max(1,Math.min(12,lTime+d));setEl('ltime',lTime+'ч');}
function profChange(){lProf=parseInt(document.getElementById('lprof').value);lTemp=PROF[lProf].dt;lTime=PROF[lProf].dh;setEl('ltemp',lTemp+'C');setEl('ltime',lTime+'ч');}
function doStart(){fetch('/api/start?profile='+lProf+'&temp='+lTemp+'&time='+lTime).catch(function(){});}
function doPause(){fetch('/api/pause').catch(function(){});}
function doStop(){if(confirm('Остановить сушку?'))fetch('/api/stop').catch(function(){});}
function doExhaust(){fetch('/api/exhaust').catch(function(){});}
function showCtrl(s,tgt){
  var h='';
  if(s=='MENU'||s=='READY'||s=='DONE'||s=='SLEEP'||s=='ERROR'){
    h+='<select id="lprof" onchange="profChange()">';
    for(var i=0;i<PROF.length;i++)h+='<option value="'+i+'"'+(i==lProf?' selected':'')+'>'+PROF[i].n+'</option>';
    h+='</select>';
    h+='<div class="row" style="margin-top:8px"><span class="label">Температура</span></div>';
    h+='<div class="adj"><button onclick="adjTemp(-1)">−</button><span id="ltemp">'+lTemp+'C</span><button onclick="adjTemp(1)">+</button></div>';
    h+='<div class="row"><span class="label">Время</span></div>';
    h+='<div class="adj"><button onclick="adjTime(-1)">−</button><span id="ltime">'+lTime+'ч</span><button onclick="adjTime(1)">+</button></div>';
    h+='<button class="btn btn-start" onclick="doStart()">СТАРТ</button>';
  } else if(s=='HEATING'||s=='DRYING'){
    lTemp=tgt;
    h+='<div class="row"><span class="label">Температура уставки</span></div>';
    h+='<div class="adj"><button onclick="adjTemp(-1)">−</button><span id="ltemp">'+tgt+'C</span><button onclick="adjTemp(1)">+</button></div>';
    h+='<div class="btn-row" style="margin-top:8px"><button class="btn btn-pause" onclick="doPause()">ПАУЗА</button><button class="btn btn-stop" onclick="doStop()">СТОП</button></div>';
  } else if(s=='PAUSED'){
    lTemp=tgt;
    h+='<div class="row"><span class="label">Температура уставки</span></div>';
    h+='<div class="adj"><button onclick="adjTemp(-1)">−</button><span id="ltemp">'+tgt+'C</span><button onclick="adjTemp(1)">+</button></div>';
    h+='<div class="btn-row" style="margin-top:8px"><button class="btn btn-resume" onclick="doPause()">ПРОДОЛЖИТЬ</button><button class="btn btn-stop" onclick="doStop()">СТОП</button></div>';
  } else if(s=='COOLDOWN'){
    h+='<p style="text-align:center;color:#888;padding:8px">Охлаждение...</p>';
  }
  setEl('ctrl',h);
}
function update(){
  fetch('/api/status').then(function(r){return r.json();}).then(function(d){
    setEl('state',d.state);
    setEl('temp','<span class="big">'+f1(d.temp)+'C</span>');
    setEl('t1',d.s1ok?f1(d.t1)+'C':'<span class="off">нет</span>');
    setEl('t2',d.s2ok?f1(d.t2)+'C':'<span class="off">нет</span>');
    setEl('target',d.target+'C');
    setEl('hum','<span class="big">'+f1(d.hum)+'%</span>');
    setEl('h1',d.s1ok?f1(d.h1)+'%':'<span class="off">—</span>');
    setEl('h2',d.s2ok?f1(d.h2)+'%':'<span class="off">—</span>');
    var hon=d.heater;
    setEl('heat','<span class="dot '+(hon?'dot-on':'dot-off')+'"></span><span class="'+(hon?'on':'off')+'">'+(hon?'ВКЛ ('+d.heaterPct+'%)':'ВЫКЛ')+'</span>');
    setEl('fan','<span class="dot '+(d.fan?'dot-on':'dot-off')+'"></span><span class="'+(d.fan?'on':'off')+'">'+(d.fan?'ВКЛ':'ВЫКЛ')+'</span>');
    setEl('exh','<span class="dot '+(d.exhaust?'dot-on':'dot-off')+'"></span><span class="'+(d.exhaust?'on':'off')+'">'+(d.exhaust?'ВКЛ':'ВЫКЛ')+'</span>');
    var eb=document.getElementById('exhbtn');if(eb)eb.textContent=d.exhaust?'Выключить вытяжку':'Включить вытяжку';
    setEl('rem',fmtTime(d.remaining));
    if(d.state!==lastState){lastState=d.state;showCtrl(d.state,d.target);}
    var active=d.state=='HEATING'||d.state=='DRYING'||d.state=='PAUSED'||d.state=='COOLDOWN';
    if(active&&!recording){recording=true;sessionStart=Date.now();tArr=[];hArr=[];tsArr=[];}
    if(!active&&recording&&(d.state=='DONE'||d.state=='MENU')){recording=false;}
    if((recording||d.state=='DONE')&&!isNaN(d.temp)){
      tArr.push(d.temp);hArr.push(d.hum);
      tsArr.push(Math.floor((Date.now()-sessionStart)/1000));
    }
    drawChart();
  }).catch(function(){});
}
function drawChart(){
  var c=document.getElementById('chart');
  if(!c||tArr.length<2)return;
  var ctx=c.getContext('2d'),W=c.offsetWidth,H=160;
  c.width=W;c.height=H;
  ctx.clearRect(0,0,W,H);
  var px=28,py=8,bx=4,timeH=18;
  var plotH=H-timeH;
  var tMin=Math.min.apply(null,tArr)-3,tMax=Math.max.apply(null,tArr)+3;
  if(tMax-tMin<10){var mid=(tMax+tMin)/2;tMin=mid-5;tMax=mid+5;}
  var totalSec=tsArr.length>1?tsArr[tsArr.length-1]:1;
  function tx(i){return px+(tsArr[i]/totalSec)*(W-px-bx);}
  function tyT(v){return py+(tMax-v)/(tMax-tMin)*(plotH-2*py);}
  function tyH(v){return py+(1-v/100)*(plotH-2*py)+py;}
  // grid horizontal
  ctx.strokeStyle='#2a2a4a';ctx.lineWidth=1;
  for(var i=0;i<4;i++){var y=py+i*(plotH-2*py)/3;ctx.beginPath();ctx.moveTo(px,y);ctx.lineTo(W-bx,y);ctx.stroke();}
  // temp axis labels (left)
  ctx.fillStyle='#e94560';ctx.font='9px sans-serif';ctx.textAlign='right';
  ctx.fillText(tMax.toFixed(0),px-2,py+4);
  ctx.fillText(((tMax+tMin)/2).toFixed(0),px-2,py+(plotH-2*py)/2+4);
  ctx.fillText(tMin.toFixed(0),px-2,plotH-py+4);
  // hum axis labels (right)
  ctx.fillStyle='#4488ff';ctx.textAlign='left';
  ctx.fillText('100',W-bx+2,py+4);
  ctx.fillText('50',W-bx+2,py+(plotH-2*py)/2+4);
  ctx.fillText('0',W-bx+2,plotH-py+4);
  // time axis labels
  ctx.fillStyle='#666';ctx.textAlign='center';ctx.font='9px sans-serif';
  var tickCount=5;
  for(var t=0;t<=tickCount;t++){
    var sec=Math.floor(totalSec*t/tickCount);
    var h=Math.floor(sec/3600),m=Math.floor((sec%3600)/60);
    var label=(h>0?h+'ч ':'')+(m<10?'0':'')+m+'м';
    var x=px+(t/tickCount)*(W-px-bx);
    ctx.fillText(label,x,H-2);
    ctx.strokeStyle='#2a2a4a';ctx.lineWidth=1;
    ctx.beginPath();ctx.moveTo(x,plotH);ctx.lineTo(x,plotH+4);ctx.stroke();
  }
  // baseline
  ctx.strokeStyle='#333';ctx.lineWidth=1;
  ctx.beginPath();ctx.moveTo(px,plotH);ctx.lineTo(W-bx,plotH);ctx.stroke();
  // temp line
  ctx.strokeStyle='#e94560';ctx.lineWidth=2;ctx.beginPath();
  tArr.forEach(function(v,i){i==0?ctx.moveTo(tx(i),tyT(v)):ctx.lineTo(tx(i),tyT(v));});ctx.stroke();
  // hum line
  ctx.strokeStyle='#4488ff';ctx.lineWidth=2;ctx.beginPath();
  hArr.forEach(function(v,i){i==0?ctx.moveTo(tx(i),tyH(v)):ctx.lineTo(tx(i),tyH(v));});ctx.stroke();
}
update();setInterval(update,2000);
</script>
</body>
</html>
)rawliteral";


// ==========================================
// EEPROM
// ==========================================
void eepromSave() {
  EEPROM.write(EEPROM_MAGIC_ADDR, EEPROM_MAGIC_VAL);
  EEPROM.write(EEPROM_PROFILE,  (uint8_t)currentProfile);
  EEPROM.write(EEPROM_TEMP,     (uint8_t)targetTemp);
  EEPROM.write(EEPROM_TIME,     (uint8_t)targetTimeHours);
  EEPROM.write(EEPROM_HUMIDITY, (uint8_t)humidityTarget);
  EEPROM.commit();
  Serial.println(F("EEPROM сохранено"));
}

void eepromLoad() {
  EEPROM.begin(EEPROM_SIZE);
  if (EEPROM.read(EEPROM_MAGIC_ADDR) == EEPROM_MAGIC_VAL) {
    currentProfile  = constrain(EEPROM.read(EEPROM_PROFILE),  0, profileCount - 1);
    targetTemp      = constrain(EEPROM.read(EEPROM_TEMP),     35, HARD_LIMIT_TEMP);
    targetTimeHours = constrain(EEPROM.read(EEPROM_TIME),     1,  12);
    humidityTarget  = constrain(EEPROM.read(EEPROM_HUMIDITY), 5,  30);
    Serial.println(F("EEPROM загружено"));
  } else {
    setProfileDefaults();
    humidityTarget = 10;
    eepromSave();
    Serial.println(F("EEPROM первый запуск — дефолты"));
  }
}

// ==========================================
// ВЕБ-СЕРВЕР
// ==========================================
const char* getStateName() {
  switch (currentState) {
    case MENU:         return "MENU";
    case SET_TEMP:     return "SET TEMP";
    case SET_TIME:     return "SET TIME";
    case SET_HUMIDITY: return "SET HUM";
    case READY:        return "READY";
    case HEATING:      return "HEATING";
    case DRYING:       return "DRYING";
    case PAUSED:       return "PAUSED";
    case COOLDOWN:     return "COOLDOWN";
    case DONE:         return "DONE";
    case ERROR_STATE:  return "ERROR";
    case SLEEP:        return "SLEEP";
    default:           return "—";
  }
}

void handleRoot() {
  webServer.send_P(200, "text/html", HTML_PAGE);
}

void handleStatus() {
  String json = "{";
  json += "\"state\":\"";    json += getStateName();               json += "\",";
  json += "\"temp\":";       json += String(currentTemp, 1);       json += ",";
  json += "\"hum\":";        json += String(currentHumidity, 1);   json += ",";
  json += "\"target\":";     json += targetTemp;                   json += ",";
  json += "\"dryHours\":";   json += targetTimeHours;              json += ",";
  json += "\"t1\":";         json += (!isnan(s1_temp) ? String(s1_temp, 1) : "null"); json += ",";
  json += "\"h1\":";         json += (!isnan(s1_hum)  ? String(s1_hum,  1) : "null"); json += ",";
  json += "\"t2\":";         json += (!isnan(s2_temp) ? String(s2_temp, 1) : "null"); json += ",";
  json += "\"h2\":";         json += (!isnan(s2_hum)  ? String(s2_hum,  1) : "null"); json += ",";
  json += "\"s1ok\":";       json += (sensor1Ok ? "true" : "false"); json += ",";
  json += "\"s2ok\":";       json += (sensor2Ok ? "true" : "false"); json += ",";
  json += "\"heater\":";     json += (heaterState ? "true" : "false"); json += ",";
  json += "\"heaterPct\":";  json += heaterPercent;                json += ",";
  json += "\"fan\":";        json += (fanPercent > 0 ? "true" : "false"); json += ",";
  json += "\"exhaust\":";    json += (exhaustOn ? "true" : "false"); json += ",";
  json += "\"remaining\":";  json += remainingSeconds;
  json += "}";
  webServer.sendHeader("Access-Control-Allow-Origin", "*");
  webServer.send(200, "application/json", json);
}

// --- Старт сушки из веба ---
void handleStart() {
  if (currentState != MENU && currentState != READY &&
      currentState != DONE && currentState != SLEEP && currentState != ERROR_STATE) {
    webServer.send(200, "application/json", "{\"ok\":false,\"error\":\"already running\"}");
    return;
  }
  if (webServer.hasArg("profile")) currentProfile  = constrain(webServer.arg("profile").toInt(), 0, profileCount - 1);
  if (webServer.hasArg("temp"))    targetTemp       = constrain(webServer.arg("temp").toInt(),    35, HARD_LIMIT_TEMP);
  if (webServer.hasArg("time"))    targetTimeHours  = constrain(webServer.arg("time").toInt(),    1,  12);
  remainingSeconds    = (long)targetTimeHours * 3600;
  heaterPercent       = 100;
  fanPercent          = 100;
  noHeatCheckActive   = false;
  exhaustLastInterval = millis();
  exhaustCooldownDone = false;
  heaterCycleStart    = millis();
  currentError        = ERR_NONE;
  u8g2.setPowerSave(0);
  eepromSave();
  currentState = HEATING;
  needRedraw   = true;
  Serial.println(F("WEB -> HEATING"));
  webServer.send(200, "application/json", "{\"ok\":true}");
}

// --- Пауза / Продолжить из веба ---
void handlePause() {
  if (currentState == HEATING || currentState == DRYING) {
    currentState = PAUSED;
    setOutputs(0, FAN_PAUSE_PERCENT);
    needRedraw = true;
    Serial.println(F("WEB -> PAUSED"));
  } else if (currentState == PAUSED) {
    if (currentTemp < targetTemp - TEMP_READY_DELTA) {
      currentState = HEATING; noHeatCheckActive = false;
      Serial.println(F("WEB -> HEATING"));
    } else {
      currentState = DRYING;
      Serial.println(F("WEB -> DRYING"));
    }
    needRedraw = true;
  }
  webServer.send(200, "application/json", "{\"ok\":true}");
}

// --- Стоп из веба ---
void handleStop() {
  if (currentState == HEATING || currentState == DRYING || currentState == PAUSED) {
    stopDrying();
    Serial.println(F("WEB -> STOP"));
  }
  webServer.send(200, "application/json", "{\"ok\":true}");
}

// --- Изменение температуры на лету ---
void handleSetTemp() {
  if (webServer.hasArg("temp")) {
    int t = constrain(webServer.arg("temp").toInt(), 35, HARD_LIMIT_TEMP);
    targetTemp = t;
    needRedraw = true;
    Serial.print(F("WEB settemp -> ")); Serial.println(t);
  }
  webServer.send(200, "application/json", "{\"ok\":true}");
}

void handleExhaust() {
  if (!exhaustOn) {
    exhaustOn      = true;
    exhaustManual  = true;
    exhaustOnStart = millis();
    digitalWrite(PIN_EXHAUST, HIGH);
    Serial.println(F("WEB вытяжка ON (ручное)"));
  } else {
    exhaustOn     = false;
    exhaustManual = false;
    digitalWrite(PIN_EXHAUST, LOW);
    Serial.println(F("WEB вытяжка OFF (ручное)"));
  }
  webServer.send(200, "application/json", "{\"ok\":true}");
}

void setupOTA() {
  ArduinoOTA.setHostname("dryer-esp8266");
  ArduinoOTA.setPassword(OTA_PASS);
  ArduinoOTA.onStart([]() {
    Serial.println(F("OTA: начало обновления"));
    digitalWrite(PIN_HEATER,  LOW);
    digitalWrite(PIN_FAN,     LOW);
    digitalWrite(PIN_EXHAUST, LOW);
  });
  ArduinoOTA.onEnd([]()   { Serial.println(F("OTA: готово")); });
  ArduinoOTA.onError([](ota_error_t e) {
    Serial.print(F("OTA ошибка: ")); Serial.println(e);
  });
  ArduinoOTA.begin();
}

void setupWebServer() {
  webServer.on("/",            handleRoot);
  webServer.on("/api/status",  handleStatus);
  webServer.on("/api/start",   handleStart);
  webServer.on("/api/pause",   handlePause);
  webServer.on("/api/stop",    handleStop);
  webServer.on("/api/settemp", handleSetTemp);
  webServer.on("/api/exhaust",  handleExhaust);
  webServer.begin();
  Serial.print(F("Веб-сервер: http://"));
  Serial.println(WiFi.localIP());
}


// ==========================================
void setupWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print(F("WiFi подключение к "));
  Serial.println(F(WIFI_SSID));
}

// SETUP
// ==========================================
void setup() {
  Serial.begin(115200);

  pinMode(PIN_HEATER,  OUTPUT);
  pinMode(PIN_FAN,     OUTPUT);
  pinMode(PIN_EXHAUST, OUTPUT);
  digitalWrite(PIN_HEATER,  LOW);
  digitalWrite(PIN_FAN,     LOW);
  digitalWrite(PIN_EXHAUST, LOW);

  pinMode(D5, INPUT_PULLUP);
  pinMode(D6, INPUT_PULLUP);
  pinMode(D0, INPUT_PULLUP);

  u8g2.begin();
  u8g2.enableUTF8Print();
  eb.setHoldTimeout(1000);
  eb.setDebTimeout(50);

  Wire.begin();
  Wire.setClock(100000);

  // --- SHT31 #1 ---
  sht31_1.begin();
  delay(500);
  sht31_1.read();
  s1_temp = sht31_1.getTemperature();
  s1_hum  = sht31_1.getHumidity();
  if (!isnan(s1_temp) && s1_temp > -40.0) {
    sensor1Ok = true;
    Serial.println(F("SHT31 #1 (0x44) OK"));
  } else {
    Serial.println(F("SHT31 #1 (0x44) не найден"));
  }

  // --- SHT31 #2 ---
  sht31_2.begin();
  delay(500);
  sht31_2.read();
  s2_temp = sht31_2.getTemperature();
  s2_hum  = sht31_2.getHumidity();
  if (!isnan(s2_temp) && s2_temp > -40.0) {
    sensor2Ok = true;
    Serial.println(F("SHT31 #2 (0x45) OK"));
  } else {
    Serial.println(F("SHT31 #2 (0x45) не найден"));
  }

  sensorOk = sensor1Ok || sensor2Ok;

  eepromLoad();

  setupWiFi();

  wdtTicker.attach(4, wdtFeed);
  ESP.wdtEnable(8000);

  Serial.println(F("Сушилка v11"));
  needRedraw = true;
}

// ==========================================
// SERIAL КОМАНДЫ
// ==========================================
void handleSerial() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();

  if (cmd.startsWith(F("fan "))) {
    int val = constrain(cmd.substring(4).toInt(), 0, 100);
    serialOverride = true;
    digitalWrite(PIN_FAN, val > 0 ? HIGH : LOW);
    Serial.print(F("Вентилятор -> ")); Serial.print(val); Serial.println(F("% [ручное]"));
  }
  else if (cmd.startsWith(F("heat "))) {
    int val = constrain(cmd.substring(5).toInt(), 0, 100);
    serialOverride = true;
    controlHeater(val);
    Serial.print(F("Нагреватель -> ")); Serial.print(val); Serial.println(F("% [ручное]"));
  }
  else if (cmd == F("exhaust on"))  { digitalWrite(PIN_EXHAUST, HIGH); Serial.println(F("Вытяжка ON [ручное]")); }
  else if (cmd == F("exhaust off")) { digitalWrite(PIN_EXHAUST, LOW);  Serial.println(F("Вытяжка OFF [ручное]")); }
  else if (cmd == F("auto"))        { serialOverride = false; Serial.println(F("Ручное управление OFF")); }
  else if (cmd == F("status")) {
    Serial.print(F("T:")); Serial.print(currentTemp);
    Serial.print(F(" H:")); Serial.print(currentHumidity);
    Serial.print(F(" S1:")); Serial.print(sensor1Ok ? "OK" : "ERR");
    Serial.print(F(" S2:")); Serial.println(sensor2Ok ? "OK" : "ERR");
  }
  else if (cmd == F("sensors")) {
    Serial.print(F("S1: T:"));
    Serial.print(isnan(s1_temp) ? 0 : s1_temp, 1);
    Serial.print(F("  H:"));
    Serial.print(isnan(s1_hum)  ? 0 : s1_hum,  1);
    Serial.print(F("%  "));
    Serial.println(sensor1Ok ? F("[OK]") : F("[ERR]"));
    Serial.print(F("S2: T:"));
    Serial.print(isnan(s2_temp) ? 0 : s2_temp, 1);
    Serial.print(F("  H:"));
    Serial.print(isnan(s2_hum)  ? 0 : s2_hum,  1);
    Serial.print(F("%  "));
    Serial.println(sensor2Ok ? F("[OK]") : F("[ERR]"));
    Serial.print(F("Avg: T:"));
    Serial.print(currentTemp, 1);
    Serial.print(F("  H:"));
    Serial.print(currentHumidity, 1);
    Serial.println(F("%"));
  }
  else if (cmd == F("ip")) {
    Serial.print(F("IP: ")); Serial.println(WiFi.localIP());
  }
  else {
    Serial.println(F("Команды: fan 0..100 / heat 0..100 / exhaust on|off / auto / status / sensors / ip"));
  }
}

// ==========================================
// ВЫТЯЖНОЙ ВЕНТИЛЯТОР
// ==========================================
void controlExhaust() {
  unsigned long now = millis();

  if (exhaustOn) {
    if (!exhaustManual) {
      unsigned long dur = (currentState == COOLDOWN) ? EXHAUST_COOLDOWN_MS : EXHAUST_ON_MS;
      if (now - exhaustOnStart >= dur) {
        exhaustOn = false;
        digitalWrite(PIN_EXHAUST, LOW);
        Serial.println(F("Вытяжка OFF"));
      }
    }
    return;
  }

  if (currentState == DRYING) {
    if (exhaustLastInterval == 0) exhaustLastInterval = now;
    if (now - exhaustLastInterval >= EXHAUST_INTERVAL_MS) {
      exhaustLastInterval = now;
      exhaustOn     = true;
      exhaustOnStart = now;
      digitalWrite(PIN_EXHAUST, HIGH);
      Serial.println(F("Вытяжка ON (DRYING, 10 сек)"));
    }
  }

  if (currentState == COOLDOWN && !exhaustCooldownDone) {
    exhaustCooldownDone = true;
    exhaustOn     = true;
    exhaustOnStart = now;
    digitalWrite(PIN_EXHAUST, HIGH);
    Serial.println(F("Вытяжка ON (COOLDOWN, 30 сек)"));
  }
}

// ==========================================
// LOOP
// ==========================================
void loop() {
  if (wdtFlag) { wdtFlag = false; ESP.wdtFeed(); }

  // WiFi: проверяем подключение каждые 5 секунд
  if (millis() - wifiLastCheck > 5000) {
    wifiLastCheck = millis();
    bool wasConnected = wifiConnected;
    wifiConnected = (WiFi.status() == WL_CONNECTED);
    if (!wasConnected && wifiConnected) {
      Serial.print(F("WiFi подключено! IP: "));
      Serial.println(WiFi.localIP());
      setupOTA();
      setupWebServer();
    }
  }

  if (wifiConnected) {
    ArduinoOTA.handle();
    webServer.handleClient();
  }

  handleSerial();
  eb.tick();
  handleEncoder();
  readSensor();
  controlLoop();
  controlExhaust();

  // Фоновая продувка после скипа COOLDOWN
  if (fanCooldownActive) {
    if (millis() >= fanCooldownEnd) {
      fanCooldownActive = false;
      digitalWrite(PIN_FAN, LOW);
      Serial.println(F("Фоновая продувка завершена"));
    } else {
      digitalWrite(PIN_FAN, HIGH);
    }
  }

  if (currentState == DONE && millis() - doneTime > SLEEP_AFTER_MS) {
    currentState = SLEEP;
    u8g2.setPowerSave(1);
    needRedraw = true;
  }

  static unsigned long lastDisplay = 0;
  if (needRedraw || millis() - lastDisplay > 300) {
    lastDisplay = millis();
    needRedraw  = false;
    updateDisplay();
  }
}

// ==========================================
// ЧТЕНИЕ ДАТЧИКОВ
// ==========================================
void readSensor() {
  static unsigned long lastRead   = 0;
  static unsigned long lastReinit = 0;
  if (millis() - lastRead < 2000) return;
  lastRead = millis();

  if (!sensor1Ok && !sensor2Ok && millis() - lastReinit > 10000) {
    lastReinit = millis();
    Serial.println(F("Переинициализация датчиков..."));
    Wire.begin();
    Wire.setClock(100000);
    delay(100);
    sht31_1.begin(); delay(300); sht31_1.read();
    if (!isnan(sht31_1.getTemperature()) && sht31_1.getTemperature() > -40.0) {
      sensor1Ok = true;
      Serial.println(F("SHT31 #1 восстановлен"));
    }
    sht31_2.begin(); delay(300); sht31_2.read();
    if (!isnan(sht31_2.getTemperature()) && sht31_2.getTemperature() > -40.0) {
      sensor2Ok = true;
      Serial.println(F("SHT31 #2 восстановлен"));
    }
    if (!sensor1Ok && !sensor2Ok) return;
  }

  float t1 = NAN, h1 = NAN, t2 = NAN, h2 = NAN;
  int count = 0;

  if (sensor1Ok) {
    bool ok = sht31_1.read();
    t1 = sht31_1.getTemperature();
    h1 = sht31_1.getHumidity();
    if (!ok || isnan(t1) || isnan(h1) || t1 < -40.0 || t1 > 125.0) {
      Serial.println(F("SHT31 #1: ошибка чтения"));
      sensor1Ok = false;
      s1_temp = NAN; s1_hum = NAN;
    } else {
      s1_temp = t1; s1_hum = h1;
      count++;
    }
  }

  if (sensor2Ok) {
    bool ok = sht31_2.read();
    t2 = sht31_2.getTemperature();
    h2 = sht31_2.getHumidity();
    if (!ok || isnan(t2) || isnan(h2) || t2 < -40.0 || t2 > 125.0) {
      Serial.println(F("SHT31 #2: ошибка чтения"));
      sensor2Ok = false;
      s2_temp = NAN; s2_hum = NAN;
    } else {
      s2_temp = t2; s2_hum = h2;
      count++;
    }
  }

  if (count == 0) {
    sensorOk = false;
    Serial.println(F("Оба датчика не отвечают!"));
    return;
  }

  sensorOk = true;

  if (count == 2) {
    currentTemp     = (t1 + t2) / 2.0;
    currentHumidity = (h1 + h2) / 2.0;
  } else if (!isnan(t1)) {
    currentTemp = t1; currentHumidity = h1;
    Serial.println(F("Работает только SHT31 #1"));
  } else {
    currentTemp = t2; currentHumidity = h2;
    Serial.println(F("Работает только SHT31 #2"));
  }

  Serial.print(F("T:")); Serial.print(currentTemp, 1);
  Serial.print(F("C  Hum:")); Serial.print(currentHumidity, 1);
  Serial.print(F("%  H:")); Serial.print(heaterPercent);
  Serial.print(heaterState ? F("%(ON)") : F("%(OFF)"));
  Serial.print(F("  Fan:")); Serial.print(fanPercent > 0 ? F("ON") : F("OFF"));
  Serial.print(F("  Exh:")); Serial.println(exhaustOn ? F("ON") : F("OFF"));
}

// ==========================================
// УПРАВЛЕНИЕ НАГРЕВАТЕЛЕМ (линейный цикл)
// ==========================================
void controlHeater(int percent) {
  unsigned long now = millis();

  if (percent >= 100) {
    digitalWrite(PIN_HEATER, HIGH);
    heaterState = true;
    return;
  }
  if (percent == 0) {
    digitalWrite(PIN_HEATER, LOW);
    heaterState = false;
    return;
  }

  const unsigned long period = 10000UL; // 10 сек цикл
  unsigned long elapsed = now - heaterCycleStart;

  if (elapsed >= period) {
    heaterCycleStart = now;
    elapsed = 0;
    heaterState = true;
    digitalWrite(PIN_HEATER, HIGH);
    return;
  }

  unsigned long onTime = (period * (unsigned long)percent) / 100UL;

  if (heaterState && elapsed >= onTime) {
    heaterState = false;
    digitalWrite(PIN_HEATER, LOW);
  }
}

// ==========================================
// ОСНОВНОЙ ЦИКЛ УПРАВЛЕНИЯ
// ==========================================
void controlLoop() {
  if (!sensorOk && currentState != MENU && currentState != SLEEP &&
      currentState != DONE && currentState != ERROR_STATE) {
    triggerError(ERR_SENSOR); return;
  }
  if (currentTemp >= HARD_LIMIT_TEMP && currentState != ERROR_STATE &&
      currentState != MENU && currentState != SLEEP) {
    triggerError(ERR_OVERHEAT); return;
  }

  switch (currentState) {

    case HEATING: {
      if (!noHeatCheckActive) {
        noHeatCheckActive = true;
        noHeatCheckStart  = millis();
        tempAtNoHeatCheck = currentTemp;
      }
      if (millis() - noHeatCheckStart > 600000UL) {
        if (currentTemp - tempAtNoHeatCheck < 3.0) {
          triggerError(ERR_NO_HEAT); return;
        }
        noHeatCheckActive = false;
      }
      heaterPercent = 100;
      fanPercent    = 100;
      if (currentTemp >= targetTemp - TEMP_READY_DELTA) {
        currentState        = DRYING;
        exhaustLastInterval = millis();
        noHeatCheckActive   = false;
        needRedraw = true;
        Serial.println(F("-> DRYING"));
      }
      break;
    }

    case DRYING: {
      // Пропорциональное управление нагревателем по температуре
      float diff = currentTemp - targetTemp;
      if      (diff >  2.0) { heaterPercent =   0; }  // перегрев — выкл
      else if (diff >  0.0) { heaterPercent =  30; }  // чуть выше уставки — 30%
      else if (diff > -3.0) { heaterPercent =  70; }  // около уставки — 70%
      else                  { heaterPercent = 100; }  // далеко ниже — 100%
      fanPercent = 100;

      static unsigned long lastTick = 0;
      if (millis() - lastTick >= 1000) {
        lastTick = millis();
        if (remainingSeconds > 0) remainingSeconds--;
        if (remainingSeconds == 0) {
          heaterPercent       = 0;
          fanPercent          = 100;
          cooldownSeconds     = COOLDOWN_SECONDS;
          exhaustCooldownDone = false;
          stopReason          = STOP_TIMER;
          currentState        = COOLDOWN;
          needRedraw          = true;
          Serial.println(F("-> COOLDOWN (таймер)"));
        }
      }
      break;
    }

    case COOLDOWN: {
      heaterPercent = 0; fanPercent = 100;
      static unsigned long lastCool = 0;
      if (millis() - lastCool >= 1000) {
        lastCool = millis();
        if (cooldownSeconds > 0) cooldownSeconds--;
        if (cooldownSeconds == 0) {
          setOutputs(0, 0);
          currentState = DONE;
          doneTime     = millis();
          needRedraw   = true;
          Serial.println(F("-> DONE"));
        }
      }
      break;
    }

    case PAUSED:
      heaterPercent = 0;
      fanPercent    = 100;
      break;

    default: break;
  }

  if (serialOverride) return;

  if (currentState == HEATING || currentState == DRYING ||
      currentState == COOLDOWN || currentState == PAUSED)
    setOutputs(heaterPercent, fanPercent);
}

void setOutputs(int heater, int fan) {
  controlHeater(heater);
  digitalWrite(PIN_FAN, fan > 0 ? HIGH : LOW);
}

void triggerError(ErrorCode err) {
  currentError = err;
  currentState = ERROR_STATE;
  digitalWrite(PIN_HEATER,  LOW);
  digitalWrite(PIN_FAN,     LOW);
  digitalWrite(PIN_EXHAUST, LOW);
  heaterPercent = 0; fanPercent = 0;
  exhaustOn     = false;
  needRedraw    = true;
  Serial.print(F("!!! ОШИБКА: ")); Serial.println(err);
}

// ==========================================
// ЭНКОДЕР
// ==========================================
void handleEncoder() {
  switch (currentState) {
    case MENU:
      if (eb.right()) { currentProfile = (currentProfile + 1) % profileCount; needRedraw = true; }
      if (eb.left())  { currentProfile = (currentProfile - 1 + profileCount) % profileCount; needRedraw = true; }
      if (eb.click()) { setProfileDefaults(); currentState = SET_TEMP; needRedraw = true; }
      break;
    case SET_TEMP:
      if (eb.right()) { targetTemp = min(targetTemp + 1, profiles[currentProfile].maxTemp); needRedraw = true; }
      if (eb.left())  { targetTemp = max(targetTemp - 1, profiles[currentProfile].minTemp); needRedraw = true; }
      if (eb.click()) { currentState = SET_TIME; needRedraw = true; }
      if (eb.hold())  { currentState = MENU;     needRedraw = true; }
      break;
    case SET_TIME:
      if (eb.right()) { targetTimeHours = min(targetTimeHours + 1, 12); needRedraw = true; }
      if (eb.left())  { targetTimeHours = max(targetTimeHours - 1, 1);  needRedraw = true; }
      if (eb.click()) { currentState = READY;    needRedraw = true; }
      if (eb.hold())  { currentState = SET_TEMP; needRedraw = true; }
      break;
    case READY:
      if (eb.click()) {
        remainingSeconds      = (long)targetTimeHours * 3600;
        heaterPercent         = 100;
        fanPercent            = 100;
        noHeatCheckActive     = false;
        exhaustLastInterval   = millis();
        exhaustCooldownDone   = false;
        heaterCycleStart      = millis();
        eepromSave();
        currentState = HEATING;
        needRedraw   = true;
        Serial.println(F("-> HEATING"));
      }
      if (eb.hold()) { currentState = SET_TIME; needRedraw = true; }
      break;
    case HEATING:
    case DRYING:
      if (eb.click()) { currentState = PAUSED; setOutputs(0, FAN_PAUSE_PERCENT); needRedraw = true; }
      if (eb.hold())  { stopDrying(); }
      break;
    case COOLDOWN:
      if (eb.hold()) {
        fanCooldownActive = true;
        fanCooldownEnd    = millis() + (unsigned long)cooldownSeconds * 1000;
        currentState      = MENU;
        needRedraw        = true;
        Serial.println(F("-> MENU (фоновая продувка)"));
      }
      break;
    case PAUSED:
      if (eb.right()) { targetTemp = min(targetTemp + 1, profiles[currentProfile].maxTemp); needRedraw = true; }
      if (eb.left())  { targetTemp = max(targetTemp - 1, profiles[currentProfile].minTemp); needRedraw = true; }
      if (eb.click()) {
        if (currentTemp < targetTemp - TEMP_READY_DELTA) {
          currentState = HEATING; noHeatCheckActive = false;
          Serial.println(F("-> HEATING (после паузы)"));
        } else {
          currentState = DRYING;
          Serial.println(F("-> DRYING (после паузы)"));
        }
        needRedraw = true;
      }
      if (eb.hold()) { stopDrying(); }
      break;
    case DONE: case SLEEP: case ERROR_STATE:
      if (eb.click() || eb.hold()) {
        u8g2.setPowerSave(0);
        currentError = ERR_NONE;
        currentState = MENU;
        needRedraw   = true;
      }
      break;
    default: break;
  }
}

void stopDrying() {
  digitalWrite(PIN_HEATER,  LOW);
  digitalWrite(PIN_EXHAUST, LOW);
  exhaustOn           = false;
  heaterPercent       = 0;
  fanPercent          = 0;
  remainingSeconds    = 0;
  cooldownSeconds     = COOLDOWN_SECONDS;
  exhaustCooldownDone = false;
  currentState        = COOLDOWN;
  needRedraw          = true;
  Serial.println(F("-> ОСТАНОВЛЕНО -> COOLDOWN"));
}

void setProfileDefaults() {
  targetTemp      = profiles[currentProfile].defaultTemp;
  targetTimeHours = profiles[currentProfile].defaultHours;
}

// ==========================================
// ДИСПЛЕЙ
// ==========================================
void updateDisplay() {
  u8g2.clearBuffer();
  switch (currentState) {
    case MENU:         drawMenuScreen();            break;
    case SET_TEMP:     drawTempScreen();            break;
    case SET_TIME:     drawTimeScreen();            break;
    case SET_HUMIDITY: drawHumidityScreen();        break;
    case READY:        drawReadyScreen();           break;
    case HEATING:      drawWorkingScreen("HOT");    break;
    case DRYING:       drawWorkingScreen("DRYING"); break;
    case PAUSED:       drawPausedScreen();          break;
    case COOLDOWN:     drawCooldownScreen();        break;
    case DONE:         drawDoneScreen();            break;
    case ERROR_STATE:  drawErrorScreen();           break;
    case SLEEP:        drawSleepScreen();           break;
  }
  u8g2.sendBuffer();
}

void drawHeader(const char* title) {
  u8g2.setDrawColor(1);
  u8g2.drawBox(0, 0, 128, 14);
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setDrawColor(0);
  int w = u8g2.getUTF8Width(title);
  int x = (128 - w) / 2;
  u8g2.drawUTF8(x,     12, title);
  u8g2.drawUTF8(x + 1, 12, title);
  u8g2.setDrawColor(1);
}

void drawMenuScreen() {
  u8g2.setFont(u8g2_font_6x12_t_cyrillic);
  char tbuf[10];
  sprintf(tbuf, "%d C", (int)currentTemp);
  u8g2.setCursor(2, 11);
  u8g2.print(tbuf);

  // WiFi индикатор
  if (wifiConnected) {
    u8g2.setCursor(100, 11);
    u8g2.print(F("WiFi"));
  }

  char hbuf[10];
  sprintf(hbuf, "%d%%", (int)currentHumidity);
  int hw = u8g2.getStrWidth(hbuf);
  u8g2.setCursor(126 - hw, 11);
  u8g2.print(hbuf);

  u8g2.drawHLine(0, 13, 128);

  u8g2.setFont(u8g2_font_9x15_t_cyrillic);
  int start = max(0, min(currentProfile - 1, profileCount - 3));
  for (int i = 0; i < 3 && (start + i) < profileCount; i++) {
    int idx = start + i;
    int y   = 30 + i * 16;
    if (idx == currentProfile) u8g2.drawStr(2, y, ">");
    u8g2.setCursor(14, y);
    u8g2.print(profiles[idx].name);
    u8g2.setCursor(90, y);
    u8g2.print(profiles[idx].defaultTemp);
    u8g2.print(F("C"));
  }
}

void drawTempScreen() {
  drawHeader("Temperature");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(2, 26);
  u8g2.print(profiles[currentProfile].name);
  u8g2.print(F(": "));
  u8g2.print(profiles[currentProfile].minTemp);
  u8g2.print(F("-"));
  u8g2.print(profiles[currentProfile].maxTemp);
  u8g2.print(F("C"));
  u8g2.setFont(u8g2_font_logisoso28_tf);
  char buf[8];
  sprintf(buf, "%dC", targetTemp);
  int w = u8g2.getStrWidth(buf);
  u8g2.setCursor((128 - w) / 2, 58);
  u8g2.print(buf);
}

void drawTimeScreen() {
  drawHeader("Dry time");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(2, 26);
  u8g2.print(profiles[currentProfile].name);
  u8g2.print(F("  "));
  u8g2.print(targetTemp);
  u8g2.print(F("C"));
  u8g2.setFont(u8g2_font_logisoso28_tf);
  char buf[8];
  sprintf(buf, "%d h", targetTimeHours);
  int w = u8g2.getStrWidth(buf);
  u8g2.setCursor((128 - w) / 2, 58);
  u8g2.print(buf);
}

void drawHumidityScreen() {
  drawHeader("Humidity limit");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(2, 26);
  u8g2.print(F("Stop when hum below:"));
  u8g2.setFont(u8g2_font_logisoso28_tf);
  char buf[8];
  sprintf(buf, "%d%%", humidityTarget);
  int w = u8g2.getStrWidth(buf);
  u8g2.setCursor((128 - w) / 2, 58);
  u8g2.print(buf);
}

void drawReadyScreen() {
  drawHeader("Ready?");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(4, 30);
  u8g2.print(F("Profile: "));
  u8g2.print(profiles[currentProfile].name);
  u8g2.setCursor(4, 46);
  u8g2.print(F("Temp: ")); u8g2.print(targetTemp); u8g2.print(F("C"));
  u8g2.setCursor(68, 46);
  u8g2.print(F("Time: ")); u8g2.print(targetTimeHours); u8g2.print(F("h"));
  u8g2.setCursor(4, 62);
  u8g2.print(F("Click -> START"));
}

void drawWorkingScreen(const char* status) {
  u8g2.setFont(u8g2_font_6x12_t_cyrillic);

  u8g2.setCursor(0, 10);
  u8g2.print(profiles[currentProfile].name);
  int sw = u8g2.getStrWidth(status);
  u8g2.drawStr(128 - sw, 10, status);
  u8g2.drawHLine(0, 12, 128);

  u8g2.setCursor(0, 24);
  u8g2.print(F("T:"));
  u8g2.print((int)currentTemp);
  u8g2.print(F("/"));
  u8g2.print(targetTemp);
  u8g2.print(F("C"));
  int pct = constrain(map((int)currentTemp, 0, targetTemp, 0, 40), 0, 40);
  u8g2.drawFrame(82, 16, 42, 8);
  if (pct > 0) u8g2.drawBox(82, 16, pct, 8);

  u8g2.setCursor(0, 36);
  u8g2.print(F("Hum:")); u8g2.print((int)currentHumidity); u8g2.print(F("%"));
  u8g2.setCursor(64, 36);
  int h = remainingSeconds / 3600;
  int m = (remainingSeconds % 3600) / 60;
  char tbuf[8];
  sprintf(tbuf, "%02d:%02d", h, m);
  u8g2.print(F("Left:")); u8g2.print(tbuf);

  u8g2.setCursor(0, 48);
  u8g2.print(F("H:")); u8g2.print(heaterState ? "ON" : "OFF");
  u8g2.setCursor(40, 48);
  u8g2.print(F("F:")); u8g2.print(fanPercent > 0 ? "ON" : "OFF");
  u8g2.setCursor(80, 48);
  u8g2.print(F("E:")); u8g2.print(exhaustOn ? "ON" : "OFF");

  u8g2.drawHLine(0, 51, 128);
  u8g2.setCursor(0, 62);
  u8g2.print(F("Click-pause  Hold-stop"));
}

void drawPausedScreen() {
  u8g2.setFont(u8g2_font_6x12_t_cyrillic);

  u8g2.setCursor(0, 10);
  u8g2.print(profiles[currentProfile].name);
  int sw = u8g2.getStrWidth("PAUSE");
  u8g2.drawStr(128 - sw, 10, "PAUSE");
  u8g2.drawHLine(0, 12, 128);

  u8g2.setCursor(0, 24);
  u8g2.print(F("T:"));
  u8g2.print((int)currentTemp);
  u8g2.print(F("C"));
  u8g2.setCursor(64, 24);
  u8g2.print(F("Temp>[ "));
  u8g2.print(targetTemp);
  u8g2.print(F(" ]"));

  u8g2.setCursor(0, 36);
  u8g2.print(F("Hum:")); u8g2.print((int)currentHumidity); u8g2.print(F("%"));
  u8g2.setCursor(64, 36);
  int h = remainingSeconds / 3600;
  int m = (remainingSeconds % 3600) / 60;
  char tbuf[8];
  sprintf(tbuf, "%02d:%02d", h, m);
  u8g2.print(F("Left:")); u8g2.print(tbuf);

  u8g2.drawHLine(0, 40, 128);
  u8g2.setCursor(0, 52);
  u8g2.print(F("Turn - set temp"));
  u8g2.setCursor(0, 62);
  u8g2.print(F("Press-start Hold-stop"));
}

void drawCooldownScreen() {
  drawHeader("Cooldown");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(4, 30);
  u8g2.print(F("Cooling down..."));
  u8g2.setCursor(4, 46);
  u8g2.print(F("Left: "));
  u8g2.print(cooldownSeconds);
  u8g2.print(F(" sec"));
  u8g2.setCursor(4, 62);
  u8g2.print(F("Hold -> skip"));
}

void drawDoneScreen() {
  drawHeader("Готово!");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(4, 28);
  switch (stopReason) {
    case STOP_TIMER:
      u8g2.print(F("Таймер завершён")); break;
    default:
      u8g2.print(F("Сушка завершена")); break;
  }
  u8g2.setCursor(4, 44);
  u8g2.print(profiles[currentProfile].name);
  u8g2.print(F(" — "));
  u8g2.print(targetTimeHours);
  u8g2.print(F("ч  Hum:"));
  u8g2.print((int)currentHumidity);
  u8g2.print(F("%"));
  u8g2.setCursor(4, 60);
  u8g2.print(F("Нажми для выхода"));
}

void drawSleepScreen() {
  u8g2.setFont(u8g2_font_6x12_t_cyrillic);
  int w = u8g2.getStrWidth("Press to start");
  u8g2.drawStr((128 - w) / 2, 36, "Press to start");
}

void drawErrorScreen() {
  drawHeader("Ошибка!");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(4, 32);
  switch (currentError) {
    case ERR_SENSOR:   u8g2.print(F("Датчик не отвечает")); break;
    case ERR_OVERHEAT: u8g2.print(F("Перегрев > 80C!"));    break;
    case ERR_NO_HEAT:  u8g2.print(F("Нет роста темп.!"));   break;
    default:           u8g2.print(F("Неизв. ошибка"));      break;
  }
  u8g2.setCursor(4, 50);
  u8g2.print(F("Нагреватель ВЫКЛ"));
  u8g2.setCursor(4, 62);
  u8g2.print(F("Нажми для сброса"));
}
