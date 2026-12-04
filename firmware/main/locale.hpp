#pragma once

#include <cstdint>
#include <string_view>

namespace watch {
enum class Language : uint8_t { English, Chinese };

struct Text {
    const char *english;
    const char *chinese;

    const char *get(Language language) const
    {
        return language == Language::Chinese ? chinese : english;
    }

    bool operator==(const Text &other) const
    {
        return std::string_view(english) == other.english;
    }
};

namespace text {
inline constexpr Text clock{"Standby", "待机"};
inline constexpr Text analog_face{"Analog", "经典指针"};
inline constexpr Text digital_face{"Digital", "大字数字"};
inline constexpr Text orbit_face{"Orbit", "环形数字"};
inline constexpr Text weather_split_face{"Split Weather", "极简双列"};
inline constexpr Text time_weather_face{"Classic Weather", "极简居中"};
inline constexpr Text weather_face{"Weather Focus", "极简气象"};
inline constexpr Text photo_pure_face{"Pure Photo", "纯照片"};
inline constexpr Text photo_face{"Photo Clock", "照片时间"};
inline constexpr Text cat_time{"Time", "时间"};
inline constexpr Text cat_photo{"Photo", "照片"};
inline constexpr Text cat_weather{"Weather", "天气"};
inline constexpr Text set_standby{"Set as Standby", "设为默认待机"};
inline constexpr Text active_standby{"Default Standby", "当前默认待机"};
inline constexpr Text standby_saved{"Standby updated", "已设为默认待机"};
inline constexpr Text no_standby_photo{"No photos yet", "暂无照片"};
inline constexpr Text photo_missing{"Photo no longer exists", "图片已不存在"};
inline constexpr Text photos_loading{"Loading…", "正在读取…"};
inline constexpr Text photos_empty{"No photos yet\nTap upload to add photos", "暂无照片\n点下方上传按钮导入照片"};
inline constexpr Text photos_read_failed{"Could not read photo", "无法读取图片"};
inline constexpr Text photos_unsupported{"Photo too large or unsupported\nUse circular crop", "图片过大或格式不支持\n请用网页圆形裁剪"};
inline constexpr Text photos_low_memory{"Not enough memory to open photo\nReopen Photos to retry", "内存不足，无法打开图片\n请重新打开图片应用"};
inline constexpr Text photos_default{"Standby Photo", "默认待机图"};
inline constexpr Text photos_set_default{"Set Standby", "设为待机图"};
inline constexpr Text badge_loading{"Loading…", "正在加载…"};
inline constexpr Text badge_unavailable{"Badge unavailable", "无法播放徽章"};
inline constexpr Text no_weather_info{"No weather info", "暂无天气信息"};
inline constexpr Text face_save_failed{"Could not save standby", "待机样式保存失败"};
inline constexpr Text settings{"Settings", "设置"};
inline constexpr Text quick{"Quick panel", "快捷设置"};
inline constexpr Text apps{"Apps", "应用"};
inline constexpr Text apps_hint{"Launcher", "启动器"};
inline constexpr Text wifi_short{"Wi-Fi", "无线"};
inline constexpr Text mute{"Mute", "静音"};
inline constexpr Text installed_apps{"App list", "应用列表"};
inline constexpr Text system_app{"System app", "系统应用"};
inline constexpr Text no_installed_apps{"No installed apps", "没有已安装的扩展应用"};
inline constexpr Text wifi{"Wi-Fi", "无线网络"};
inline constexpr Text bluetooth{"Bluetooth", "蓝牙"};
inline constexpr Text connected_devices{"Connected devices", "已连接设备"};
inline constexpr Text no_connected_devices{"No connected devices", "暂无已连接设备"};
inline constexpr Text bluetooth_scan{"Scan devices", "扫描设备"};
inline constexpr Text bluetooth_busy{"Bluetooth is in use", "蓝牙正在使用"};
inline constexpr Text bluetooth_unavailable{"Bluetooth unavailable", "蓝牙不可用"};
inline constexpr Text bluetooth_scan_failed{"Bluetooth scan failed", "蓝牙扫描失败"};
inline constexpr Text bluetooth_connect_failed{"Bluetooth connection failed", "蓝牙连接失败"};
inline constexpr Text bluetooth_disconnect{"Disconnect", "断开连接"};
inline constexpr Text bluetooth_stop{"Stop Bluetooth", "停止蓝牙"};
inline constexpr Text bluetooth_stopping{"Stopping Bluetooth…", "正在停止蓝牙…"};
inline constexpr Text brightness{"Brightness", "亮度"};
inline constexpr Text volume{"Volume", "音量"};
inline constexpr Text timeout{"Screen timeout", "熄屏时间"};
inline constexpr Text screen_off{"Screen off", "自动熄屏"};
inline constexpr Text about{"About", "关于"};
inline constexpr Text storage{"Storage", "存储"};
inline constexpr Text storage_summary{"Volume and app data", "空间与应用数据"};
inline constexpr Text storage_used{"Used", "已用"};
inline constexpr Text storage_available{"Available", "可用"};
inline constexpr Text clean_residue{"Clean app residue", "清理应用残留存储"};
inline constexpr Text clean_confirm{"Confirm cleanup", "确认清理"};
inline constexpr Text clean_prompt{"Permanently delete data left by uninstalled apps?", "永久删除已卸载应用保留的数据？"};
inline constexpr Text clean_done{"App residue cleared", "应用残留已清理"};
inline constexpr Text no_residue{"No app residue", "没有应用残留"};
inline constexpr Text clean_failed{"Cleanup incomplete", "清理未完成"};
inline constexpr Text language{"Language", "语言"};
inline constexpr Text password{"Password", "网络密码"};
inline constexpr Text enter_password{"Enter password", "输入密码"};
inline constexpr Text connect{"Connect", "连接"};
inline constexpr Text space{"Space", "空格"};
inline constexpr Text scan{"Scan", "扫描"};
inline constexpr Text turn_on{"Turn on", "开启"};
inline constexpr Text turn_off{"Turn off", "关闭"};
inline constexpr Text on{"On", "已开启"};
inline constexpr Text off{"Off", "已关闭"};
inline constexpr Text connected{"Connected", "已连接"};
inline constexpr Text never{"Never", "常亮"};
inline constexpr Text seconds{" s", " 秒"};
inline constexpr Text minutes{" min", " 分钟"};
inline constexpr Text unavailable{"Unavailable", "不可用"};
inline constexpr Text uninstall_app{"Uninstall app", "卸载应用"};
inline constexpr Text confirm_remove{"Confirm uninstall", "确认卸载"};
inline constexpr Text data_retained{"App data will be kept.", "卸载后保留应用数据。"};
inline constexpr Text app_changed{"App changed. Select it again.", "应用已变更，请重新选择"};
inline constexpr Text removed{"App removed", "应用已卸载"};
inline constexpr Text remove_failed{"Could not remove app", "无法卸载应用"};
inline constexpr Text open_failed{"Could not open app", "无法打开应用"};
inline constexpr Text app_waiting_memory{"Waiting for memory…", "正在等待内存释放…"};
inline constexpr Text app_memory_unavailable{"Not enough memory to open app", "内存不足，无法打开应用"};
inline constexpr Text app_loading{"Loading…", "正在加载…"};
inline constexpr Text time_connect_wifi{"Connect Wi-Fi to set time", "请连接 Wi-Fi 校时"};
inline constexpr Text time_wait_for_wifi{"Waiting for Wi-Fi to set time", "等待联网校时"};
inline constexpr Text time_syncing{"Syncing time…", "正在校时…"};
inline constexpr Text battery_unavailable{"Battery unavailable", "无法读取电量"};
inline constexpr Text charging{"Charging", "充电中"};
inline constexpr Text charged{"Full", "已充满"};
inline constexpr Text usb_power{"USB power", "USB 供电"};
inline constexpr Text no_battery{"No battery", "未检测到电池"};
inline constexpr Text short_password{"Enter at least 8 characters", "请输入至少 8 个字符"};
inline constexpr Text wifi_off{"Wi-Fi off", "无线网络已关闭"};
inline constexpr Text wifi_station_mode{"Wi-Fi mode", "无线模式"};
inline constexpr Text wifi_hotspot_mode{"AP mode", "AP 模式"};
inline constexpr Text wifi_mode_failed{"Could not switch Wi-Fi mode", "无法切换 Wi-Fi 模式"};
inline constexpr Text wifi_hotspot_on{"Hotspot on", "热点已开启"};
inline constexpr Text wifi_app_hotspot_busy{"An app is using the hotspot", "应用正在使用热点"};
inline constexpr Text wifi_receiver_busy{"ESPAgent is using Wi-Fi", "ESPAgent 正在使用 Wi-Fi"};
inline constexpr Text wifi_hotspot_name{"AP name", "热点名称"};
inline constexpr Text wifi_hotspot_password{"AP password", "热点密码"};
inline constexpr Text wifi_hotspot_name_hint{"Use 1–32 bytes for the name", "名称需要 1–32 字节"};
inline constexpr Text wifi_hotspot_password_hint{"Use 8–63 ASCII characters", "密码须为 8–63 位 ASCII 字符"};
inline constexpr Text wifi_hotspot_save_failed{"Could not save hotspot settings", "无法保存热点设置"};
inline constexpr Text wifi_saved_networks{"Saved networks", "已保存的网络"};
inline constexpr Text wifi_no_saved_networks{"No saved networks", "暂无已保存的网络"};
inline constexpr Text wifi_nearby_networks{"Nearby networks", "附近网络"};
inline constexpr Text wifi_saved{"Saved", "已保存"};
inline constexpr Text wifi_forget{"Forget network", "忘记此网络"};
inline constexpr Text wifi_forget_failed{"Could not forget network", "无法删除网络记录"};
inline constexpr Text save{"Save", "保存"};
inline constexpr Text wifi_details_title{"Network", "网络详情"};
inline constexpr Text ip_address{"IPv4 address", "IPv4 地址"};
inline constexpr Text gateway{"Gateway", "网关"};
inline constexpr Text netmask{"Subnet mask", "子网掩码"};
inline constexpr Text primary_dns{"DNS 1", "DNS 1"};
inline constexpr Text backup_dns{"DNS 2", "DNS 2"};
inline constexpr Text wifi_unavailable{"Wi-Fi unavailable", "无线网络不可用"};
inline constexpr Text scan_ready{"Ready to scan", "可以扫描网络"};
inline constexpr Text turn_off_failed{"Could not turn Wi-Fi off", "无法关闭无线网络"};
inline constexpr Text scan_failed{"Could not scan", "无法扫描网络"};
inline constexpr Text scanning{"Scanning...", "正在扫描…"};
inline constexpr Text connect_failed{"Could not connect", "无法连接网络"};
inline constexpr Text connecting{"Connecting...", "正在连接…"};
inline constexpr Text check_password{"Check network and password", "请检查网络和密码"};
inline constexpr Text read_networks_failed{"Could not read networks", "无法读取网络列表"};
inline constexpr Text no_networks{"No supported networks found", "未找到支持的网络"};
inline constexpr Text choose_network{"Choose a network", "请选择网络"};
inline constexpr Text disconnected{"Disconnected", "连接已断开"};
inline constexpr Text wifi_auth_failed{"Wi-Fi authentication failed", "无线网络认证失败"};
inline constexpr Text reenter_password{"Re-enter password", "重新输入密码"};
inline constexpr Text connection_timeout{"Connection timed out", "连接超时"};
inline constexpr Text scan_timeout{"Scan timed out", "扫描超时"};
inline constexpr Text controls{"Controls", "系统操作"};
inline constexpr Text bottom_mode{"Bottom gesture", "底部手势"};
inline constexpr Text physical_buttons{"Physical buttons", "实体按键"};
inline constexpr Text bottom_visible{"Show handle", "显示横线"};
inline constexpr Text bottom_hidden{"Hide handle", "隐藏横线"};
inline constexpr Text bottom_disabled{"Disabled", "停用手势"};
inline constexpr Text power_single{"PWR · Single press", "电源键 · 单击"};
inline constexpr Text power_double{"PWR · Double press", "电源键 · 双击"};
inline constexpr Text power_hold{"PWR · Hold", "电源键 · 长按"};
inline constexpr Text boot_single{"BOOT · Single press", "BOOT 键 · 单击"};
inline constexpr Text boot_double{"BOOT · Double press", "BOOT 键 · 双击"};
inline constexpr Text boot_hold{"BOOT · Hold", "BOOT 键 · 长按"};
inline constexpr Text key_none{"No action", "无操作"};
inline constexpr Text key_display{"Wake / sleep", "亮屏／熄屏"};
inline constexpr Text key_launcher{"App menu", "应用菜单"};
inline constexpr Text key_back{"Back", "返回"};
inline constexpr Text key_app{"Active app", "交给应用"};
inline constexpr Text power_menu{"Power", "电源"};
inline constexpr Text shutdown{"Shut down", "关机"};
inline constexpr Text restart{"Restart", "重启"};
inline constexpr Text cancel{"Cancel", "取消"};
inline constexpr Text background_activity{"Background activity", "后台活动"};
inline constexpr Text background_empty{"Nothing running in the background", "没有应用在后台运行"};
inline constexpr Text background_running{"Running in the background", "正在后台运行"};
inline constexpr Text background_timer_stop{"Ending this cancels its timer", "结束后会取消计时"};
inline constexpr Text background_audio_stop{"Ending this stops playback", "结束后会停止播放"};
inline constexpr Text background_receiver_stop{"Ending this disconnects mirroring", "结束后会断开投屏"};
inline constexpr Text background_end{"End activity", "结束后台"};
inline constexpr Text background_open_app{"Open app", "打开应用"};
inline constexpr Text background_stopping{"Ending activity…", "正在结束后台…"};
inline constexpr Text background_stop_failed{"Could not end activity", "无法结束后台活动"};
inline constexpr Text confirm_queue_busy{"Busy. Hold again.", "系统繁忙，请重新长按"};
inline constexpr Text hold_to_confirm{"Hold to confirm", "长按确认"};
inline constexpr Text shutdown_failed{"Could not shut down", "无法关机"};
inline constexpr Text flashing_title{"Updating Firmware", "正在刷入固件"};
inline constexpr Text flashing_subtitle{"Do not unplug USB\nWill reboot automatically", "请勿断开数据线\n刷写完成后将自动重启"};
inline constexpr Text memory_used{"Memory used", "已用内存"};
inline constexpr Text hardware{
    "ESP32-S3  /  32 MB Flash\n8 MB PSRAM  /  466 x 466\nESP-IDF 6.0.3\nESP-Brookesia 0.8",
    "ESP32-S3  /  32 MB 闪存\n8 MB 内存  /  466 x 466\nESP-IDF 6.0.3\nESP-Brookesia 0.8",
};
} // namespace text
} // namespace watch
