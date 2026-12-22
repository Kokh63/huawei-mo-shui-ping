#include "web_server.h"

#include <string.h>

#include "esp_http_server.h"
#include "esp_log.h"

#include "ble/ble_protocol.h"

static const char *TAG = "web";
static httpd_handle_t server;
static web_command_dispatch_fn command_dispatch;
static void *dispatch_context;

static const char INDEX_HTML[] =
    "<!doctype html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>墨屏管理</title><style>"
    "body{font:16px sans-serif;background:#f4f0e7;color:#29251f;margin:0;padding:16px}"
    "main{max-width:680px;margin:auto}section{background:#fffdf8;border:1px solid #ddd5c5;"
    "border-radius:14px;padding:16px;margin:12px 0}h1{font-size:23px}h2{font-size:18px}"
    "label{display:block;margin:10px 0 4px}input,select,button{font:inherit;padding:10px;"
    "border:1px solid #c9c1b2;border-radius:8px;box-sizing:border-box}input,select{width:100%}"
    "button{background:#a13b29;color:white;border:0;margin:6px 4px 0 0}"
    ".line{display:flex;gap:8px}.line input{flex:1}.line button{width:76px}"
    "#status{white-space:pre-wrap;color:#385644}"
    "</style></head><body><main><h1>墨屏设备管理</h1>"
    "<p>HTTP 不加密，仅在可信局域网使用；不要转发到公网。</p>"
    "<section><h2>设备</h2><div id=\"status\">正在读取设备状态…</div>"
    "<button onclick=\"refreshScreen()\">刷新屏幕</button>"
    "<button onclick=\"nextPhoto()\">切换下一张</button></section>"
    "<section><h2>显示</h2><label>显示模式</label><select id=\"mode\">"
    "<option value=\"0\">日历</option><option value=\"1\">相框</option></select>"
    "<button onclick=\"setMode()\">保存模式</button><label>屏幕方向</label>"
    "<select id=\"rotation\"><option value=\"0\">0°</option><option value=\"1\">90°</option>"
    "<option value=\"2\">180°</option><option value=\"3\">270°</option></select>"
    "<button onclick=\"setRotation()\">保存方向</button></section>"
    "<section><h2>自动任务与休眠（分钟）</h2>"
    "<label>相册自动切图（0 关闭）</label><div class=\"line\"><input id=\"photo\" type=\"number\" min=\"0\" max=\"1440\">"
    "<button onclick=\"saveSchedule(0,'photo')\">保存</button></div>"
    "<label>日历天气更新</label><div class=\"line\"><input id=\"weather\" type=\"number\" min=\"1\" max=\"1440\">"
    "<button onclick=\"saveSchedule(1,'weather')\">保存</button></div>"
    "<label>无操作后深睡</label><div class=\"line\"><input id=\"sleep\" type=\"number\" min=\"1\" max=\"1440\">"
    "<button onclick=\"saveSchedule(2,'sleep')\">保存</button></div></section>"
    "<section><h2>Wi-Fi 配网</h2><label>Wi-Fi 名称</label><input id=\"ssid\" maxlength=\"32\">"
    "<label>Wi-Fi 密码（开放网络可留空）</label><input id=\"password\" type=\"password\" maxlength=\"64\">"
    "<button onclick=\"saveWifi()\">连接 Wi-Fi</button></section>"
    "<section><h2>日历与天气</h2><label>时区</label><input id=\"timezone\" value=\"Asia/Shanghai\">"
    "<button onclick=\"saveTimezone()\">保存时区</button><label>今日计划</label>"
    "<input id=\"plan\" maxlength=\"30\"><button onclick=\"savePlan()\">保存计划</button>"
    "<label>纬度（-90 至 90）</label><input id=\"lat\" type=\"number\" step=\"0.01\">"
    "<label>经度（-180 至 180）</label><input id=\"lon\" type=\"number\" step=\"0.01\">"
    "<button onclick=\"saveLocation()\">保存位置</button><label>和风天气 API Host</label>"
    "<input id=\"host\" placeholder=\"example.qweatherapi.com\"><label>和风天气 API Key</label>"
    "<input id=\"key\" type=\"password\"><button onclick=\"saveWeather()\">保存天气配置</button>"
    "<button onclick=\"weatherNow()\">立即更新天气</button></section>"
    "<section><h2>上传照片</h2><p>图片会居中裁剪为屏幕比例并转换为黑、白、黄、红四色。上传不会改变当前显示模式。</p>"
    "<label>目标照片槽</label><select id=\"photoSlot\"><option value=\"0\">照片 1</option>"
    "<option value=\"1\">照片 2</option><option value=\"2\">照片 3</option><option value=\"3\">照片 4</option></select>"
    "<label>选择图片</label><input id=\"photoFile\" type=\"file\" accept=\"image/*\">"
    "<button id=\"uploadButton\" onclick=\"uploadPhoto()\">转换并上传</button>"
    "<button id=\"cancelUpload\" onclick=\"cancelPhotoUpload()\" hidden>取消上传</button>"
    "<div id=\"uploadStatus\" role=\"status\"></div></section></main><script>"
    "let seq=1;const enc=new TextEncoder();"
    "function crc(a,n){let c=65535;for(let i=0;i<n;i++){c^=a[i]<<8;for(let b=0;b<8;b++)c=((c<<1)^((c&32768)?4129:0))&65535}return c}"
    "function u32(n){n=Number(n)>>>0;return[n&255,(n>>>8)&255,(n>>>16)&255,(n>>>24)&255]}"
    "async function cmd(t,p=[]){let s=seq++&65535,a=new Uint8Array(10+p.length);"
    "a.set([69,80,1,t,s&255,s>>8,p.length&255,p.length>>8]);a.set(p,8);"
    "let c=crc(a,a.length-2);a[a.length-2]=c&255;a[a.length-1]=c>>8;"
    "let r=await fetch('/api/command',{method:'POST',headers:{'Content-Type':'application/octet-stream'},body:a});"
    "if(!r.ok)throw Error('HTTP '+r.status);let z=new Uint8Array(await r.arrayBuffer());"
    "if(z.length<11||z.length!=(z[6]|(z[7]<<8))+10||z[0]!=69||z[1]!=80||z[3]!=(t|128)||z[4]!=(s&255)||z[5]!=(s>>8)||"
    "crc(z,z.length-2)!=(z[z.length-2]|(z[z.length-1]<<8)))throw Error('响应校验失败');"
    "if(z[8]!=0)throw Error('设备命令失败，状态码 '+z[8]);return z.slice(9,-2)}"
    "function msg(s){document.getElementById('status').textContent=s}"
    "async function load(){try{let d=await cmd(0x15);let v=new DataView(d.buffer,d.byteOffset,d.byteLength);"
    "if(d.length!=12)throw Error('计划设置格式错误');document.getElementById('photo').value=v.getUint32(0,true)/60;"
    "document.getElementById('weather').value=v.getUint32(4,true)/60;document.getElementById('sleep').value=v.getUint32(8,true)/60;"
    "let i=await cmd(1);if(i.length>4){document.getElementById('mode').value=i[1]<=1?i[1]:0;"
    "document.getElementById('rotation').value=i[2];msg('Wi-Fi '+((i[4]&1)?'已连接':'未连接')+'；NTP '+((i[4]&2)?'已同步':'未同步'))}}"
    "catch(e){msg(e.message)}}"
    "async function saveSchedule(k,id){try{let m=Number(document.getElementById(id).value);"
    "if(!Number.isInteger(m)||m<0||m>1440||(k&&m===0))throw Error('请输入有效分钟数');"
    "await cmd(0x16,[k,...u32(m*60)]);msg('间隔已保存')}catch(e){msg(e.message)}}"
    "async function setMode(){try{await cmd(3,[Number(document.getElementById('mode').value)]);msg('显示模式已保存')}catch(e){msg(e.message)}}"
    "async function setRotation(){try{await cmd(2,[Number(document.getElementById('rotation').value)]);msg('屏幕方向已保存')}catch(e){msg(e.message)}}"
    "async function refreshScreen(){try{await cmd(4);msg('刷新请求已受理')}catch(e){msg(e.message)}}"
    "async function nextPhoto(){try{await cmd(5);msg('已切换照片')}catch(e){msg(e.message)}}"
    "async function saveWifi(){try{let s=enc.encode(document.getElementById('ssid').value),p=enc.encode(document.getElementById('password').value);"
    "if(!s.length||s.length>32||p.length>64)throw Error('SSID 需 1–32 字节，密码最多 64 字节');"
    "await cmd(8,[s.length,p.length,...s,...p]);msg('Wi-Fi 凭据已保存，设备正在连接')}catch(e){msg(e.message)}}"
    "async function saveTimezone(){try{await cmd(6,[...enc.encode(document.getElementById('timezone').value)]);msg('时区已保存')}catch(e){msg(e.message)}}"
    "async function savePlan(){try{let p=enc.encode(document.getElementById('plan').value);if(p.length>30)throw Error('计划最多 30 字节');"
    "await cmd(14,[...p]);msg('计划已保存')}catch(e){msg(e.message)}}"
    "async function saveLocation(){try{let a=Number(document.getElementById('lat').value),b=Number(document.getElementById('lon').value);"
    "if(!Number.isFinite(a)||!Number.isFinite(b)||Math.abs(a)>90||Math.abs(b)>180)throw Error('经纬度无效');"
    "await cmd(7,[...u32(Math.round(a*1e7)),...u32(Math.round(b*1e7))]);msg('位置已保存')}catch(e){msg(e.message)}}"
    "async function saveWeather(){try{let h=enc.encode(document.getElementById('host').value.trim()),k=enc.encode(document.getElementById('key').value.trim());"
    "if(h.length>96||k.length>64)throw Error('Host 或 Key 超出长度限制');"
    "await cmd(18,h.length||k.length?[h.length,...h,...k]:[]);msg('天气配置已保存')}catch(e){msg(e.message)}}"
    "async function weatherNow(){try{await cmd(9);msg('天气更新请求已受理')}catch(e){msg(e.message)}}"
    "let photoCancelRequested=false,photoUploading=false;"
    "function cancelPhotoUpload(){if(photoUploading){photoCancelRequested=true;document.getElementById('cancelUpload').disabled=true;"
    "document.getElementById('uploadStatus').textContent='正在取消上传…'}}"
    "function crc32(a){let c=0xffffffff;for(let i=0;i<a.length;i++){c^=a[i];for(let b=0;b<8;b++)c=(c>>>1)^((c&1)?0xedb88320:0)}return(c^0xffffffff)>>>0}"
    "function pixelIndex(x,y,r){if(r===1)return(551-x)*768+y;if(r===2)return(551-y)*768+767-x;"
    "if(r===3)return x*768+767-y;return y*768+x}"
    "const inkPalette=[[0,0,0],[255,255,255],[255,255,0],[255,0,0]];"
    "function nearestColor(r,g,b){let best=Infinity,idx=0;"
    "for(let i=0;i<4;i++){let dr=r-inkPalette[i][0],dg=g-inkPalette[i][1],db=b-inkPalette[i][2],d=dr*dr+dg*dg+db*db;"
    "if(d<best){best=d;idx=i}}return idx}"
    "function addError(row,pos,r,g,b,w){row[pos]+=r*w;row[pos+1]+=g*w;row[pos+2]+=b*w}"
    "function quantize(imageData,w,h,r){let out=new Uint8Array(768*552/4),rows=[0,1,2].map(()=>new Float32Array((w+4)*3));"
    "let px=imageData.data;for(let y=0;y<h;y++){let row=rows[y%3],next=rows[(y+1)%3],last=rows[(y+2)%3],step=(y&1)?-1:1;"
    "for(let i=0;i<w;i++){let x=step===1?i:w-1-i,src=(y*w+x)*4,pos=(x+2)*3;"
    "let red=Math.max(0,Math.min(255,px[src]+row[pos])),green=Math.max(0,Math.min(255,px[src+1]+row[pos+1]));"
    "let blue=Math.max(0,Math.min(255,px[src+2]+row[pos+2])),color=nearestColor(red,green,blue),palette=inkPalette[color];"
    "let physical=pixelIndex(x,y,r);out[physical>>>2]|=color<<(6-2*(physical&3));"
    "let dr=red-palette[0],dg=green-palette[1],db=blue-palette[2],dx=step*3;"
    "addError(row,pos+dx,dr,dg,db,7/16);addError(next,pos-dx,dr,dg,db,3/16);"
    "addError(next,pos,dr,dg,db,5/16);addError(next,pos+dx,dr,dg,db,1/16)}row.fill(0)}return out}"
    "async function uploadPhoto(){if(photoUploading)return;let file=document.getElementById('photoFile').files[0];"
    "if(!file){document.getElementById('uploadStatus').textContent='请先选择图片';return}"
    "photoUploading=true;photoCancelRequested=false;let begun=false,completed=false;"
    "let button=document.getElementById('uploadButton'),cancel=document.getElementById('cancelUpload'),status=document.getElementById('uploadStatus');"
    "button.disabled=true;cancel.hidden=false;cancel.disabled=false;"
    "try{status.textContent='正在读取并转换图片…';let bitmap=await createImageBitmap(file),rotation=Number(document.getElementById('rotation').value);"
    "let w=(rotation&1)?552:768,h=(rotation&1)?768:552,aspect=w/h,sourceAspect=bitmap.width/bitmap.height;"
    "let sx=0,sy=0,sw=bitmap.width,sh=bitmap.height;if(sourceAspect>aspect){sw=bitmap.height*aspect;sx=(bitmap.width-sw)/2}"
    "else{sh=bitmap.width/aspect;sy=(bitmap.height-sh)/2}let canvas=document.createElement('canvas');canvas.width=w;canvas.height=h;"
    "let context=canvas.getContext('2d',{willReadFrequently:true});if(!context)throw Error('无法创建图片转换画布');"
    "context.fillStyle='#fff';context.fillRect(0,0,w,h);context.drawImage(bitmap,sx,sy,sw,sh,0,0,w,h);bitmap.close();"
    "let packed=quantize(context.getImageData(0,0,w,h),w,h,rotation),checksum=crc32(packed),slot=Number(document.getElementById('photoSlot').value);"
    "let id=(Date.now()^Math.floor(Math.random()*4294967296))>>>0;status.textContent='正在准备照片槽…';"
    "let begin=await cmd(10,[...u32(id),slot,...u32(packed.length),...u32(checksum)]);begun=true;"
    "if(begin.length!==9)throw Error('设备返回的上传信息格式错误');let start=new DataView(begin.buffer,begin.byteOffset,begin.byteLength);"
    "if(start.getUint8(0)!==slot||start.getUint32(5,true)!==packed.length)throw Error('设备返回的照片槽或长度不匹配');"
    "let offset=start.getUint32(1,true);if(offset>packed.length)throw Error('设备返回的上传偏移无效');"
    "while(offset<packed.length){if(photoCancelRequested){await cmd(13);begun=false;status.textContent='上传已取消';return}"
    "let count=Math.min(768,packed.length-offset),part=packed.subarray(offset,offset+count);"
    "let nextData=await cmd(11,[...u32(offset),...part]),next=new DataView(nextData.buffer,nextData.byteOffset,nextData.byteLength);"
    "if(nextData.length!==4)throw Error('设备返回的分片确认格式错误');let accepted=next.getUint32(0,true);"
    "if(accepted<offset+count||accepted>packed.length)throw Error('设备确认的照片偏移异常');offset=accepted;"
    "status.textContent='上传中 '+Math.floor(offset*100/packed.length)+'%'}"
    "if(photoCancelRequested){await cmd(13);begun=false;status.textContent='上传已取消';return}"
    "status.textContent='正在校验并保存照片…';let endData=await cmd(12,[...u32(checksum)]);"
    "if(endData.length!==9)throw Error('设备返回的提交信息格式错误');let end=new DataView(endData.buffer,endData.byteOffset,endData.byteLength);"
    "if(end.getUint8(0)!==slot||end.getUint32(1,true)!==id||end.getUint32(5,true)!==packed.length)throw Error('设备提交的照片信息不匹配');"
    "begun=false;completed=true;status.textContent='照片上传完成，槽位 '+(slot+1)+' 已保存'}"
    "catch(e){if(begun&&!completed){try{await cmd(13)}catch(cleanup){status.textContent=e.message+'；上传清理失败：'+cleanup.message;return}}"
    "status.textContent=e.message}finally{photoUploading=false;button.disabled=false;cancel.hidden=true;cancel.disabled=false}}"
    "load();"
    "</script></body></html>";

static esp_err_t index_get(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, INDEX_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t command_post(httpd_req_t *request)
{
    if (!command_dispatch || request->content_len < BLE_PROTO_HEADER_SIZE + BLE_PROTO_CRC_SIZE ||
        request->content_len > BLE_PROTO_MAX_FRAME) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid command frame");
    }

    uint8_t input[BLE_PROTO_MAX_FRAME];
    size_t received = 0;
    while (received < request->content_len) {
        const int count = httpd_req_recv(request, (char *)input + received,
                                         request->content_len - received);
        if (count <= 0) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Request body incomplete");
        }
        received += (size_t)count;
    }

    uint8_t output[BLE_PROTO_MAX_FRAME];
    size_t output_len = 0;
    const esp_err_t err = command_dispatch(input, received, output,
                                           sizeof(output), &output_len,
                                           dispatch_context);
    if (err != ESP_OK || output_len > sizeof(output)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid command");
    }
    httpd_resp_set_type(request, "application/octet-stream");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, (const char *)output, (ssize_t)output_len);
}

esp_err_t web_server_start(web_command_dispatch_fn dispatch, void *ctx)
{
    if (!dispatch || server) return ESP_ERR_INVALID_ARG;
    command_dispatch = dispatch;
    dispatch_context = ctx;

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.max_open_sockets = 2;
    config.lru_purge_enable = true;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) return err;

    const httpd_uri_t index = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = index_get,
    };
    const httpd_uri_t command = {
        .uri = "/api/command",
        .method = HTTP_POST,
        .handler = command_post,
    };
    err = httpd_register_uri_handler(server, &index);
    if (err == ESP_OK) err = httpd_register_uri_handler(server, &command);
    if (err != ESP_OK) {
        httpd_stop(server);
        server = NULL;
        return err;
    }
    ESP_LOGI(TAG, "HTTP management server started");
    return ESP_OK;
}

esp_err_t web_server_stop(void)
{
    if (!server) return ESP_OK;
    const esp_err_t err = httpd_stop(server);
    if (err == ESP_OK) {
        server = NULL;
        command_dispatch = NULL;
        dispatch_context = NULL;
    }
    return err;
}
