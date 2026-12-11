#include "lcd_display.h"
#include "gif/lvgl_gif.h"
#include "settings.h"
#include "lvgl_theme.h"
#include "assets/lang_config.h"

#include <vector>
#include <algorithm>
#include <font_awesome.h>
#include <cJSON.h>
#include <esp_log.h>
#include <esp_err.h>
#include <esp_lvgl_port.h>
#include <esp_psram.h>
#include <esp_random.h>
#include <memory>
#include <cstring>

#include "board.h"

#define TAG "LcdDisplay"

LV_FONT_DECLARE(BUILTIN_TEXT_FONT);
LV_FONT_DECLARE(BUILTIN_ICON_FONT);
LV_FONT_DECLARE(font_awesome_30_4);

void LcdDisplay::InitializeLcdThemes() {
    auto text_font = std::make_shared<LvglBuiltInFont>(&BUILTIN_TEXT_FONT);
    auto icon_font = std::make_shared<LvglBuiltInFont>(&BUILTIN_ICON_FONT);
    auto large_icon_font = std::make_shared<LvglBuiltInFont>(&font_awesome_30_4);

    // light theme
    auto light_theme = new LvglTheme("light");
    light_theme->set_background_color(lv_color_hex(0xFFFFFF));          //rgb(255, 255, 255)
    light_theme->set_text_color(lv_color_hex(0x000000));                //rgb(0, 0, 0)
    light_theme->set_chat_background_color(lv_color_hex(0xE0E0E0));     //rgb(224, 224, 224)
    light_theme->set_user_bubble_color(lv_color_hex(0x00FF00));         //rgb(0, 128, 0)
    light_theme->set_assistant_bubble_color(lv_color_hex(0xDDDDDD));    //rgb(221, 221, 221)
    light_theme->set_system_bubble_color(lv_color_hex(0xFFFFFF));       //rgb(255, 255, 255)
    light_theme->set_system_text_color(lv_color_hex(0x000000));         //rgb(0, 0, 0)
    light_theme->set_border_color(lv_color_hex(0x000000));              //rgb(0, 0, 0)
    light_theme->set_low_battery_color(lv_color_hex(0x000000));         //rgb(0, 0, 0)
    light_theme->set_text_font(text_font);
    light_theme->set_icon_font(icon_font);
    light_theme->set_large_icon_font(large_icon_font);

    // dark theme
    auto dark_theme = new LvglTheme("dark");
#if CONFIG_ABO_USB_PROTOCOL
    // Abo: el mismo fondo del panel de la ventana de Abo (COL_PANEL = rgb(24, 27, 31))
    dark_theme->set_background_color(lv_color_hex(0x181B1F));
    dark_theme->set_text_color(lv_color_hex(0xECEAE3));
    dark_theme->set_chat_background_color(lv_color_hex(0x181B1F));
#else
    dark_theme->set_background_color(lv_color_hex(0x000000));           //rgb(0, 0, 0)
    dark_theme->set_text_color(lv_color_hex(0xFFFFFF));                 //rgb(255, 255, 255)
    dark_theme->set_chat_background_color(lv_color_hex(0x1F1F1F));      //rgb(31, 31, 31)
#endif
    dark_theme->set_user_bubble_color(lv_color_hex(0x00FF00));          //rgb(0, 128, 0)
    dark_theme->set_assistant_bubble_color(lv_color_hex(0x222222));     //rgb(34, 34, 34)
    dark_theme->set_system_bubble_color(lv_color_hex(0x000000));        //rgb(0, 0, 0)
    dark_theme->set_system_text_color(lv_color_hex(0xFFFFFF));          //rgb(255, 255, 255)
    dark_theme->set_border_color(lv_color_hex(0xFFFFFF));               //rgb(255, 255, 255)
    dark_theme->set_low_battery_color(lv_color_hex(0xFF0000));          //rgb(255, 0, 0)
    dark_theme->set_text_font(text_font);
    dark_theme->set_icon_font(icon_font);
    dark_theme->set_large_icon_font(large_icon_font);

    auto& theme_manager = LvglThemeManager::GetInstance();
    theme_manager.RegisterTheme("light", light_theme);
    theme_manager.RegisterTheme("dark", dark_theme);
}

LcdDisplay::LcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width, int height)
    : panel_io_(panel_io), panel_(panel) {
    width_ = width;
    height_ = height;

    // Initialize LCD themes
    InitializeLcdThemes();

    // Load theme from settings
    Settings settings("display", false);
#if CONFIG_ABO_USB_PROTOCOL
    std::string theme_name = settings.GetString("theme", "dark");   // Abo: fondo oscuro, como su ventana
#else
    std::string theme_name = settings.GetString("theme", "light");
#endif
    current_theme_ = LvglThemeManager::GetInstance().GetTheme(theme_name);

    // Create a timer to hide the preview image
    esp_timer_create_args_t preview_timer_args = {
        .callback = [](void* arg) {
            LcdDisplay* display = static_cast<LcdDisplay*>(arg);
            display->SetPreviewImage(nullptr);
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "preview_timer",
        .skip_unhandled_events = false,
    };
    esp_timer_create(&preview_timer_args, &preview_timer_);
}

SpiLcdDisplay::SpiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                           int width, int height, int offset_x, int offset_y, bool mirror_x, bool mirror_y, bool swap_xy)
    : LcdDisplay(panel_io, panel, width, height) {

    // draw white
    std::vector<uint16_t> buffer(width_, 0xFFFF);
    for (int y = 0; y < height_; y++) {
        esp_lcd_panel_draw_bitmap(panel_, 0, y, width_, y + 1, buffer.data());
    }

    // Set the display to on
    ESP_LOGI(TAG, "Turning display on");
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();

#if CONFIG_SPIRAM
    // lv image cache, currently only PNG is supported
    size_t psram_size_mb = esp_psram_get_size() / 1024 / 1024;
    if (psram_size_mb >= 8) {
        lv_image_cache_resize(2 * 1024 * 1024, true);
        ESP_LOGI(TAG, "Use 2MB of PSRAM for image cache");
    } else if (psram_size_mb >= 2) {
        lv_image_cache_resize(512 * 1024, true);
        ESP_LOGI(TAG, "Use 512KB of PSRAM for image cache");
    }
#endif

    ESP_LOGI(TAG, "Initialize LVGL port");
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority = 1;
#if CONFIG_SOC_CPU_CORES_NUM > 1
    port_cfg.task_affinity = 1;
#endif
    lvgl_port_init(&port_cfg);

    ESP_LOGI(TAG, "Adding LCD display");
    const lvgl_port_display_cfg_t display_cfg = {
        .io_handle = panel_io_,
        .panel_handle = panel_,
        .control_handle = nullptr,
        .buffer_size = static_cast<uint32_t>(width_ * 20),
        .double_buffer = false,
        .trans_size = 0,
        .hres = static_cast<uint32_t>(width_),
        .vres = static_cast<uint32_t>(height_),
        .monochrome = false,
        .rotation = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_dma = 1,
            .buff_spiram = 0,
            .sw_rotate = 0,
            .swap_bytes = 1,
            .full_refresh = 0,
            .direct_mode = 0,
        },
    };

    display_ = lvgl_port_add_disp(&display_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Failed to add display");
        return;
    }

    if (offset_x != 0 || offset_y != 0) {
        lv_display_set_offset(display_, offset_x, offset_y);
    }

    SetupUI();
}

// RGB LCD实现
RgbLcdDisplay::RgbLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                           int width, int height, int offset_x, int offset_y,
                           bool mirror_x, bool mirror_y, bool swap_xy)
    : LcdDisplay(panel_io, panel, width, height) {

    // draw white
    std::vector<uint16_t> buffer(width_, 0xFFFF);
    for (int y = 0; y < height_; y++) {
        esp_lcd_panel_draw_bitmap(panel_, 0, y, width_, y + 1, buffer.data());
    }

    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();

    ESP_LOGI(TAG, "Initialize LVGL port");
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority = 1;
    port_cfg.timer_period_ms = 50;
    lvgl_port_init(&port_cfg);

    ESP_LOGI(TAG, "Adding LCD display");
    const lvgl_port_display_cfg_t display_cfg = {
        .io_handle = panel_io_,
        .panel_handle = panel_,
        .buffer_size = static_cast<uint32_t>(width_ * 20),
        .double_buffer = true,
        .hres = static_cast<uint32_t>(width_),
        .vres = static_cast<uint32_t>(height_),
        .rotation = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
        .flags = {
            .buff_dma = 1,
            .swap_bytes = 0,
            .full_refresh = 1,
            .direct_mode = 1,
        },
    };

    const lvgl_port_display_rgb_cfg_t rgb_cfg = {
        .flags = {
            .bb_mode = true,
            .avoid_tearing = true,
        }
    };
    
    display_ = lvgl_port_add_disp_rgb(&display_cfg, &rgb_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Failed to add RGB display");
        return;
    }
    
    if (offset_x != 0 || offset_y != 0) {
        lv_display_set_offset(display_, offset_x, offset_y);
    }

    SetupUI();
}

MipiLcdDisplay::MipiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                            int width, int height,  int offset_x, int offset_y,
                            bool mirror_x, bool mirror_y, bool swap_xy)
    : LcdDisplay(panel_io, panel, width, height) {

    // Set the display to on
    ESP_LOGI(TAG, "Turning display on");
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();

    ESP_LOGI(TAG, "Initialize LVGL port");
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_port_init(&port_cfg);

    ESP_LOGI(TAG, "Adding LCD display");
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = panel_io,
        .panel_handle = panel,
        .control_handle = nullptr,
        .buffer_size = static_cast<uint32_t>(width_ * 50),
        .double_buffer = false,
        .hres = static_cast<uint32_t>(width_),
        .vres = static_cast<uint32_t>(height_),
        .monochrome = false,
        /* Rotation values must be same as used in esp_lcd for initial settings of the screen */
        .rotation = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
        .flags = {
            .buff_dma = true,
            .buff_spiram =false,
            .sw_rotate = false,
        },
    };

    const lvgl_port_display_dsi_cfg_t dpi_cfg = {
        .flags = {
            .avoid_tearing = false,
        }
    };
    display_ = lvgl_port_add_disp_dsi(&disp_cfg, &dpi_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Failed to add display");
        return;
    }

    if (offset_x != 0 || offset_y != 0) {
        lv_display_set_offset(display_, offset_x, offset_y);
    }

    SetupUI();
}

LcdDisplay::~LcdDisplay() {
    SetPreviewImage(nullptr);
    
    // Clean up GIF controller
    if (gif_controller_) {
        gif_controller_->Stop();
        gif_controller_.reset();
    }
    
    if (preview_timer_ != nullptr) {
        esp_timer_stop(preview_timer_);
        esp_timer_delete(preview_timer_);
    }

    if (preview_image_ != nullptr) {
        lv_obj_del(preview_image_);
    }
    if (chat_message_label_ != nullptr) {
        lv_obj_del(chat_message_label_);
    }
    if (emoji_label_ != nullptr) {
        lv_obj_del(emoji_label_);
    }
    if (emoji_image_ != nullptr) {
        lv_obj_del(emoji_image_);
    }
    if (emoji_box_ != nullptr) {
        lv_obj_del(emoji_box_);
    }
    if (content_ != nullptr) {
        lv_obj_del(content_);
    }
    if (status_bar_ != nullptr) {
        lv_obj_del(status_bar_);
    }
    if (side_bar_ != nullptr) {
        lv_obj_del(side_bar_);
    }
    if (container_ != nullptr) {
        lv_obj_del(container_);
    }
    if (display_ != nullptr) {
        lv_display_delete(display_);
    }

    if (panel_ != nullptr) {
        esp_lcd_panel_del(panel_);
    }
    if (panel_io_ != nullptr) {
        esp_lcd_panel_io_del(panel_io_);
    }
}

bool LcdDisplay::Lock(int timeout_ms) {
    return lvgl_port_lock(timeout_ms);
}

void LcdDisplay::Unlock() {
    lvgl_port_unlock();
}

#if CONFIG_USE_WECHAT_MESSAGE_STYLE
void LcdDisplay::SetupUI() {
    DisplayLockGuard lock(this);

    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    auto text_font = lvgl_theme->text_font()->font();
    auto icon_font = lvgl_theme->icon_font()->font();
    auto large_icon_font = lvgl_theme->large_icon_font()->font();

    auto screen = lv_screen_active();
    lv_obj_set_style_text_font(screen, text_font, 0);
    lv_obj_set_style_text_color(screen, lvgl_theme->text_color(), 0);
    lv_obj_set_style_bg_color(screen, lvgl_theme->background_color(), 0);

    /* Container */
    container_ = lv_obj_create(screen);
    lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(container_, 0, 0);
    lv_obj_set_flex_flow(container_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(container_, 0, 0);
    lv_obj_set_style_border_width(container_, 0, 0);
    lv_obj_set_style_pad_row(container_, 0, 0);
    lv_obj_set_style_bg_color(container_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_border_color(container_, lvgl_theme->border_color(), 0);

    /* Status bar */
    status_bar_ = lv_obj_create(container_);
    lv_obj_set_size(status_bar_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(status_bar_, 0, 0);
    lv_obj_set_style_bg_color(status_bar_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_text_color(status_bar_, lvgl_theme->text_color(), 0);
    
    /* Content - Chat area */
    content_ = lv_obj_create(container_);
    lv_obj_set_style_radius(content_, 0, 0);
    lv_obj_set_width(content_, LV_HOR_RES);
    lv_obj_set_flex_grow(content_, 1);
    lv_obj_set_style_pad_all(content_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_border_width(content_, 0, 0);
    lv_obj_set_style_bg_color(content_, lvgl_theme->chat_background_color(), 0); // Background for chat area

    // Enable scrolling for chat content
    lv_obj_set_scrollbar_mode(content_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_dir(content_, LV_DIR_VER);
    
    // Create a flex container for chat messages
    lv_obj_set_flex_flow(content_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(content_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(content_, lvgl_theme->spacing(4), 0); // Space between messages

    // We'll create chat messages dynamically in SetChatMessage
    chat_message_label_ = nullptr;

    /* Status bar */
    lv_obj_set_flex_flow(status_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_all(status_bar_, 0, 0);
    lv_obj_set_style_border_width(status_bar_, 0, 0);
    lv_obj_set_style_pad_column(status_bar_, 0, 0);
    lv_obj_set_style_pad_top(status_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_bottom(status_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_left(status_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_pad_right(status_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_scrollbar_mode(status_bar_, LV_SCROLLBAR_MODE_OFF);
    // 设置状态栏的内容垂直居中
    lv_obj_set_flex_align(status_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    network_label_ = lv_label_create(status_bar_);
    lv_label_set_text(network_label_, "");
    lv_obj_set_style_text_font(network_label_, icon_font, 0);
    lv_obj_set_style_text_color(network_label_, lvgl_theme->text_color(), 0);

    notification_label_ = lv_label_create(status_bar_);
    lv_obj_set_flex_grow(notification_label_, 1);
    lv_obj_set_style_text_align(notification_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(notification_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(notification_label_, "");
    lv_obj_add_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);

    status_label_ = lv_label_create(status_bar_);
    lv_obj_set_flex_grow(status_label_, 1);
    lv_label_set_long_mode(status_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(status_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(status_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(status_label_, Lang::Strings::INITIALIZING);
    
    mute_label_ = lv_label_create(status_bar_);
    lv_label_set_text(mute_label_, "");
    lv_obj_set_style_text_font(mute_label_, icon_font, 0);
    lv_obj_set_style_text_color(mute_label_, lvgl_theme->text_color(), 0);

    battery_label_ = lv_label_create(status_bar_);
    lv_label_set_text(battery_label_, "");
    lv_obj_set_style_text_font(battery_label_, icon_font, 0);
    lv_obj_set_style_text_color(battery_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_margin_left(battery_label_, lvgl_theme->spacing(2), 0); // 添加左边距，与前面的元素分隔

    low_battery_popup_ = lv_obj_create(screen);
    lv_obj_set_scrollbar_mode(low_battery_popup_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_size(low_battery_popup_, LV_HOR_RES * 0.9, text_font->line_height * 2);
    lv_obj_align(low_battery_popup_, LV_ALIGN_BOTTOM_MID, 0, -lvgl_theme->spacing(4));
    lv_obj_set_style_bg_color(low_battery_popup_, lvgl_theme->low_battery_color(), 0);
    lv_obj_set_style_radius(low_battery_popup_, lvgl_theme->spacing(4), 0);
    low_battery_label_ = lv_label_create(low_battery_popup_);
    lv_label_set_text(low_battery_label_, Lang::Strings::BATTERY_NEED_CHARGE);
    lv_obj_set_style_text_color(low_battery_label_, lv_color_white(), 0);
    lv_obj_center(low_battery_label_);
    lv_obj_add_flag(low_battery_popup_, LV_OBJ_FLAG_HIDDEN);

    emoji_image_ = lv_img_create(screen);
    lv_obj_align(emoji_image_, LV_ALIGN_TOP_MID, 0, text_font->line_height + lvgl_theme->spacing(8));

    // Display AI logo while booting
    emoji_label_ = lv_label_create(screen);
    lv_obj_center(emoji_label_);
    lv_obj_set_style_text_font(emoji_label_, large_icon_font, 0);
    lv_obj_set_style_text_color(emoji_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(emoji_label_, FONT_AWESOME_MICROCHIP_AI);
}
#if CONFIG_IDF_TARGET_ESP32P4
#define  MAX_MESSAGES 40
#else
#define  MAX_MESSAGES 20
#endif
void LcdDisplay::SetChatMessage(const char* role, const char* content) {
    DisplayLockGuard lock(this);
    if (content_ == nullptr) {
        return;
    }
    
    // 检查消息数量是否超过限制
    uint32_t child_count = lv_obj_get_child_cnt(content_);
    if (child_count >= MAX_MESSAGES) {
        // 删除最早的消息（第一个子对象）
        lv_obj_t* first_child = lv_obj_get_child(content_, 0);
        lv_obj_t* last_child = lv_obj_get_child(content_, child_count - 1);
        if (first_child != nullptr) {
            lv_obj_del(first_child);
        }
        // Scroll to the last message immediately
        if (last_child != nullptr) {
            lv_obj_scroll_to_view_recursive(last_child, LV_ANIM_OFF);
        }
    }
    
    // 折叠系统消息（如果是系统消息，检查最后一个消息是否也是系统消息）
    if (strcmp(role, "system") == 0) {
        if (child_count > 0) {
            // 获取最后一个消息容器
            lv_obj_t* last_container = lv_obj_get_child(content_, child_count - 1);
            if (last_container != nullptr && lv_obj_get_child_cnt(last_container) > 0) {
                // 获取容器内的气泡
                lv_obj_t* last_bubble = lv_obj_get_child(last_container, 0);
                if (last_bubble != nullptr) {
                    // 检查气泡类型是否为系统消息
                    void* bubble_type_ptr = lv_obj_get_user_data(last_bubble);
                    if (bubble_type_ptr != nullptr && strcmp((const char*)bubble_type_ptr, "system") == 0) {
                        // 如果最后一个消息也是系统消息，则删除它
                        lv_obj_del(last_container);
                    }
                }
            }
        }
    } else {
        // 隐藏居中显示的 AI logo
        lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
    }

    //避免出现空的消息框
    if(strlen(content) == 0) {
        return;
    }

    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    auto text_font = lvgl_theme->text_font()->font();

    // Create a message bubble
    lv_obj_t* msg_bubble = lv_obj_create(content_);
    lv_obj_set_style_radius(msg_bubble, 8, 0);
    lv_obj_set_scrollbar_mode(msg_bubble, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_border_width(msg_bubble, 0, 0);
    lv_obj_set_style_pad_all(msg_bubble, lvgl_theme->spacing(4), 0);

    // Create the message text
    lv_obj_t* msg_text = lv_label_create(msg_bubble);
    lv_label_set_text(msg_text, content);
    
    // 计算文本实际宽度
    lv_coord_t text_width = lv_txt_get_width(content, strlen(content), text_font, 0);

    // 计算气泡宽度
    lv_coord_t max_width = LV_HOR_RES * 85 / 100 - 16;  // 屏幕宽度的85%
    lv_coord_t min_width = 20;  
    lv_coord_t bubble_width;
    
    // 确保文本宽度不小于最小宽度
    if (text_width < min_width) {
        text_width = min_width;
    }

    // 如果文本宽度小于最大宽度，使用文本宽度
    if (text_width < max_width) {
        bubble_width = text_width; 
    } else {
        bubble_width = max_width;
    }
    
    // 设置消息文本的宽度
    lv_obj_set_width(msg_text, bubble_width);  // 减去padding
    lv_label_set_long_mode(msg_text, LV_LABEL_LONG_WRAP);

    // 设置气泡宽度
    lv_obj_set_width(msg_bubble, bubble_width);
    lv_obj_set_height(msg_bubble, LV_SIZE_CONTENT);

    // Set alignment and style based on message role
    if (strcmp(role, "user") == 0) {
        // User messages are right-aligned with green background
        lv_obj_set_style_bg_color(msg_bubble, lvgl_theme->user_bubble_color(), 0);
        lv_obj_set_style_bg_opa(msg_bubble, LV_OPA_70, 0);
        // Set text color for contrast
        lv_obj_set_style_text_color(msg_text, lvgl_theme->text_color(), 0);
        
        // 设置自定义属性标记气泡类型
        lv_obj_set_user_data(msg_bubble, (void*)"user");
        
        // Set appropriate width for content
        lv_obj_set_width(msg_bubble, LV_SIZE_CONTENT);
        lv_obj_set_height(msg_bubble, LV_SIZE_CONTENT);
        
        // Don't grow
        lv_obj_set_style_flex_grow(msg_bubble, 0, 0);
    } else if (strcmp(role, "assistant") == 0) {
        // Assistant messages are left-aligned with white background
        lv_obj_set_style_bg_color(msg_bubble, lvgl_theme->assistant_bubble_color(), 0);
        lv_obj_set_style_bg_opa(msg_bubble, LV_OPA_70, 0);
        // Set text color for contrast
        lv_obj_set_style_text_color(msg_text, lvgl_theme->text_color(), 0);
        
        // 设置自定义属性标记气泡类型
        lv_obj_set_user_data(msg_bubble, (void*)"assistant");
        
        // Set appropriate width for content
        lv_obj_set_width(msg_bubble, LV_SIZE_CONTENT);
        lv_obj_set_height(msg_bubble, LV_SIZE_CONTENT);
        
        // Don't grow
        lv_obj_set_style_flex_grow(msg_bubble, 0, 0);
    } else if (strcmp(role, "system") == 0) {
        // System messages are center-aligned with light gray background
        lv_obj_set_style_bg_color(msg_bubble, lvgl_theme->system_bubble_color(), 0);
        lv_obj_set_style_bg_opa(msg_bubble, LV_OPA_70, 0);
        // Set text color for contrast
        lv_obj_set_style_text_color(msg_text, lvgl_theme->system_text_color(), 0);
        
        // 设置自定义属性标记气泡类型
        lv_obj_set_user_data(msg_bubble, (void*)"system");
        
        // Set appropriate width for content
        lv_obj_set_width(msg_bubble, LV_SIZE_CONTENT);
        lv_obj_set_height(msg_bubble, LV_SIZE_CONTENT);
        
        // Don't grow
        lv_obj_set_style_flex_grow(msg_bubble, 0, 0);
    }
    
    // Create a full-width container for user messages to ensure right alignment
    if (strcmp(role, "user") == 0) {
        // Create a full-width container
        lv_obj_t* container = lv_obj_create(content_);
        lv_obj_set_width(container, LV_HOR_RES);
        lv_obj_set_height(container, LV_SIZE_CONTENT);
        
        // Make container transparent and borderless
        lv_obj_set_style_bg_opa(container, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(container, 0, 0);
        lv_obj_set_style_pad_all(container, 0, 0);
        
        // Move the message bubble into this container
        lv_obj_set_parent(msg_bubble, container);
        
        // Right align the bubble in the container
        lv_obj_align(msg_bubble, LV_ALIGN_RIGHT_MID, -25, 0);
        
        // Auto-scroll to this container
        lv_obj_scroll_to_view_recursive(container, LV_ANIM_ON);
    } else if (strcmp(role, "system") == 0) {
        // 为系统消息创建全宽容器以确保居中对齐
        lv_obj_t* container = lv_obj_create(content_);
        lv_obj_set_width(container, LV_HOR_RES);
        lv_obj_set_height(container, LV_SIZE_CONTENT);
        
        // 使容器透明且无边框
        lv_obj_set_style_bg_opa(container, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(container, 0, 0);
        lv_obj_set_style_pad_all(container, 0, 0);
        
        // 将消息气泡移入此容器
        lv_obj_set_parent(msg_bubble, container);
        
        // 将气泡居中对齐在容器中
        lv_obj_align(msg_bubble, LV_ALIGN_CENTER, 0, 0);
        
        // 自动滚动底部
        lv_obj_scroll_to_view_recursive(container, LV_ANIM_ON);
    } else {
        // For assistant messages
        // Left align assistant messages
        lv_obj_align(msg_bubble, LV_ALIGN_LEFT_MID, 0, 0);

        // Auto-scroll to the message bubble
        lv_obj_scroll_to_view_recursive(msg_bubble, LV_ANIM_ON);
    }
    
    // Store reference to the latest message label
    chat_message_label_ = msg_text;
}

void LcdDisplay::SetPreviewImage(std::unique_ptr<LvglImage> image) {
    DisplayLockGuard lock(this);
    if (content_ == nullptr) {
        return;
    }

    if (image == nullptr) {
        return;
    }
    
    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    // Create a message bubble for image preview
    lv_obj_t* img_bubble = lv_obj_create(content_);
    lv_obj_set_style_radius(img_bubble, 8, 0);
    lv_obj_set_scrollbar_mode(img_bubble, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_border_width(img_bubble, 0, 0);
    lv_obj_set_style_pad_all(img_bubble, lvgl_theme->spacing(4), 0);
    
    // Set image bubble background color (similar to system message)
    lv_obj_set_style_bg_color(img_bubble, lvgl_theme->assistant_bubble_color(), 0);
    lv_obj_set_style_bg_opa(img_bubble, LV_OPA_70, 0);
    
    // 设置自定义属性标记气泡类型
    lv_obj_set_user_data(img_bubble, (void*)"image");

    // Create the image object inside the bubble
    lv_obj_t* preview_image = lv_image_create(img_bubble);
    
    // Calculate appropriate size for the image
    lv_coord_t max_width = LV_HOR_RES * 70 / 100;  // 70% of screen width
    lv_coord_t max_height = LV_VER_RES * 50 / 100; // 50% of screen height
    
    // Calculate zoom factor to fit within maximum dimensions
    auto img_dsc = image->image_dsc();
    lv_coord_t img_width = img_dsc->header.w;
    lv_coord_t img_height = img_dsc->header.h;
    if (img_width == 0 || img_height == 0) {
        img_width = max_width;
        img_height = max_height;
        ESP_LOGW(TAG, "Invalid image dimensions: %ld x %ld, using default dimensions: %ld x %ld", img_width, img_height, max_width, max_height);
    }
    
    lv_coord_t zoom_w = (max_width * 256) / img_width;
    lv_coord_t zoom_h = (max_height * 256) / img_height;
    lv_coord_t zoom = (zoom_w < zoom_h) ? zoom_w : zoom_h;
    
    // Ensure zoom doesn't exceed 256 (100%)
    if (zoom > 256) zoom = 256;
    
    // Set image properties
    lv_image_set_src(preview_image, img_dsc);
    lv_image_set_scale(preview_image, zoom);
    
    // Add event handler to clean up LvglImage when image is deleted
    // We need to transfer ownership of the unique_ptr to the event callback
    LvglImage* raw_image = image.release(); // 释放智能指针的所有权
    lv_obj_add_event_cb(preview_image, [](lv_event_t* e) {
        LvglImage* img = (LvglImage*)lv_event_get_user_data(e);
        if (img != nullptr) {
            delete img; // 通过删除 LvglImage 对象来正确释放内存
        }
    }, LV_EVENT_DELETE, (void*)raw_image);
    
    // Calculate actual scaled image dimensions
    lv_coord_t scaled_width = (img_width * zoom) / 256;
    lv_coord_t scaled_height = (img_height * zoom) / 256;
    
    // Set bubble size to be 16 pixels larger than the image (8 pixels on each side)
    lv_obj_set_width(img_bubble, scaled_width + 16);
    lv_obj_set_height(img_bubble, scaled_height + 16);
    
    // Don't grow in flex layout
    lv_obj_set_style_flex_grow(img_bubble, 0, 0);
    
    // Center the image within the bubble
    lv_obj_center(preview_image);
    
    // Left align the image bubble like assistant messages
    lv_obj_align(img_bubble, LV_ALIGN_LEFT_MID, 0, 0);

    // Auto-scroll to the image bubble
    lv_obj_scroll_to_view_recursive(img_bubble, LV_ANIM_ON);
}
#else
void LcdDisplay::SetupUI() {
    DisplayLockGuard lock(this);
    LvglTheme* lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    auto text_font = lvgl_theme->text_font()->font();
    auto icon_font = lvgl_theme->icon_font()->font();
    auto large_icon_font = lvgl_theme->large_icon_font()->font();

    auto screen = lv_screen_active();
    lv_obj_set_style_text_font(screen, text_font, 0);
    lv_obj_set_style_text_color(screen, lvgl_theme->text_color(), 0);
    lv_obj_set_style_bg_color(screen, lvgl_theme->background_color(), 0);

    /* Container */
    container_ = lv_obj_create(screen);
    lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(container_, 0, 0);
    lv_obj_set_flex_flow(container_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(container_, 0, 0);
    lv_obj_set_style_border_width(container_, 0, 0);
    lv_obj_set_style_pad_row(container_, 0, 0);
    lv_obj_set_style_bg_color(container_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_border_color(container_, lvgl_theme->border_color(), 0);

    /* Status bar */
    status_bar_ = lv_obj_create(container_);
    lv_obj_set_size(status_bar_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(status_bar_, 0, 0);
    lv_obj_set_style_bg_color(status_bar_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_text_color(status_bar_, lvgl_theme->text_color(), 0);
    lv_obj_set_flex_flow(status_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_top(status_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_bottom(status_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_left(status_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_pad_right(status_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_border_width(status_bar_, 0, 0);
    lv_obj_set_style_pad_column(status_bar_, 0, 0);
    
    /* Content */
    content_ = lv_obj_create(container_);
    lv_obj_set_scrollbar_mode(content_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_radius(content_, 0, 0);
    lv_obj_set_width(content_, LV_HOR_RES);
    lv_obj_set_flex_grow(content_, 1);
    lv_obj_set_style_pad_all(content_, 0, 0);
    lv_obj_set_style_border_width(content_, 0, 0);
    lv_obj_set_style_bg_color(content_, lvgl_theme->chat_background_color(), 0);

    lv_obj_set_flex_flow(content_, LV_FLEX_FLOW_COLUMN); // 垂直布局（从上到下）
    lv_obj_set_flex_align(content_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_SPACE_EVENLY); // 子对象居中对齐，等距分布

    emoji_box_ = lv_obj_create(content_);
    lv_obj_set_size(emoji_box_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(emoji_box_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(emoji_box_, 0, 0);
    lv_obj_set_style_border_width(emoji_box_, 0, 0);

    emoji_label_ = lv_label_create(emoji_box_);
    lv_obj_set_style_text_font(emoji_label_, large_icon_font, 0);
    lv_obj_set_style_text_color(emoji_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(emoji_label_, FONT_AWESOME_MICROCHIP_AI);

    emoji_image_ = lv_img_create(emoji_box_);
    lv_obj_center(emoji_image_);
    lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);

    preview_image_ = lv_image_create(content_);
    lv_obj_set_size(preview_image_, width_ / 2, height_ / 2);
    lv_obj_align(preview_image_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);

    chat_message_label_ = lv_label_create(content_);
    lv_label_set_text(chat_message_label_, "");
    lv_obj_set_width(chat_message_label_, width_ * 0.9); // 限制宽度为屏幕宽度的 90%
    lv_label_set_long_mode(chat_message_label_, LV_LABEL_LONG_WRAP); // 设置为自动换行模式
    lv_obj_set_style_text_align(chat_message_label_, LV_TEXT_ALIGN_CENTER, 0); // 设置文本居中对齐
    lv_obj_set_style_text_color(chat_message_label_, lvgl_theme->text_color(), 0);

#if CONFIG_ABO_USB_PROTOCOL
    // Abo: la pantalla es redonda. La cara va arriba, pegada a la barra de estado, y el texto justo debajo,
    // angosto y con 3 líneas como máximo, para que no se pierda por los bordes curvos de abajo.
    lv_obj_set_flex_align(content_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(content_, 0, 0);
    lv_obj_set_width(chat_message_label_, width_ * 0.62);
    // la barra de estado, más abajo: arriba el círculo es muy angosto y el texto se cortaba
    lv_obj_set_style_pad_top(status_bar_, 10, 0);
    lv_obj_set_height(chat_message_label_, lv_font_get_line_height(text_font) * 3);
    lv_label_set_long_mode(chat_message_label_, LV_LABEL_LONG_DOT);
#endif

    /* Status bar */
    network_label_ = lv_label_create(status_bar_);
    lv_label_set_text(network_label_, "");
    lv_obj_set_style_text_font(network_label_, icon_font, 0);
    lv_obj_set_style_text_color(network_label_, lvgl_theme->text_color(), 0);

    notification_label_ = lv_label_create(status_bar_);
    lv_obj_set_flex_grow(notification_label_, 1);
    lv_obj_set_style_text_align(notification_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(notification_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(notification_label_, "");
    lv_obj_add_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);

    status_label_ = lv_label_create(status_bar_);
    lv_obj_set_flex_grow(status_label_, 1);
    lv_label_set_long_mode(status_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(status_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(status_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(status_label_, Lang::Strings::INITIALIZING);

    mute_label_ = lv_label_create(status_bar_);
    lv_label_set_text(mute_label_, "");
    lv_obj_set_style_text_font(mute_label_, icon_font, 0);
    lv_obj_set_style_text_color(mute_label_, lvgl_theme->text_color(), 0);

    battery_label_ = lv_label_create(status_bar_);
    lv_label_set_text(battery_label_, "");
    lv_obj_set_style_text_font(battery_label_, icon_font, 0);
    lv_obj_set_style_text_color(battery_label_, lvgl_theme->text_color(), 0);

    low_battery_popup_ = lv_obj_create(screen);
    lv_obj_set_scrollbar_mode(low_battery_popup_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_size(low_battery_popup_, LV_HOR_RES * 0.9, text_font->line_height * 2);
    lv_obj_align(low_battery_popup_, LV_ALIGN_BOTTOM_MID, 0, -lvgl_theme->spacing(4));
    lv_obj_set_style_bg_color(low_battery_popup_, lvgl_theme->low_battery_color(), 0);
    lv_obj_set_style_radius(low_battery_popup_, lvgl_theme->spacing(4), 0);
    
    low_battery_label_ = lv_label_create(low_battery_popup_);
    lv_label_set_text(low_battery_label_, Lang::Strings::BATTERY_NEED_CHARGE);
    lv_obj_set_style_text_color(low_battery_label_, lv_color_white(), 0);
    lv_obj_center(low_battery_label_);
    lv_obj_add_flag(low_battery_popup_, LV_OBJ_FLAG_HIDDEN);
}

void LcdDisplay::SetPreviewImage(std::unique_ptr<LvglImage> image) {
    DisplayLockGuard lock(this);
    if (preview_image_ == nullptr) {
        ESP_LOGE(TAG, "Preview image is not initialized");
        return;
    }

    if (image == nullptr) {
        esp_timer_stop(preview_timer_);
        lv_obj_remove_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
        preview_image_cached_.reset();
        if (gif_controller_) {
            gif_controller_->Start();
        }
        return;
    }

    preview_image_cached_ = std::move(image);
    auto img_dsc = preview_image_cached_->image_dsc();
    // 设置图片源并显示预览图片
    lv_image_set_src(preview_image_, img_dsc);
    if (img_dsc->header.w > 0 && img_dsc->header.h > 0) {
        // zoom factor 0.5
        lv_image_set_scale(preview_image_, 128 * width_ / img_dsc->header.w);
    }

    // Hide emoji_box_
    if (gif_controller_) {
        gif_controller_->Stop();
    }
    lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
    esp_timer_stop(preview_timer_);
    ESP_ERROR_CHECK(esp_timer_start_once(preview_timer_, PREVIEW_IMAGE_DURATION_MS * 1000));
}

void LcdDisplay::SetChatMessage(const char* role, const char* content) {
    DisplayLockGuard lock(this);
    if (chat_message_label_ == nullptr) {
        return;
    }
    lv_label_set_text(chat_message_label_, content);
}
#endif

void LcdDisplay::SetAboAnillo(int milesimas, uint32_t color) {
    DisplayLockGuard lock(this);
    if (milesimas < 0) {
        if (abo_anillo_ != nullptr) {
            lv_obj_add_flag(abo_anillo_, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    if (abo_anillo_ == nullptr) {
        // Sobre todo lo demás y pegado al borde: lo que falta del temporizador o del pomodoro
        abo_anillo_ = lv_arc_create(lv_layer_top());
        lv_obj_set_size(abo_anillo_, width_, height_);
        lv_obj_center(abo_anillo_);
        lv_arc_set_rotation(abo_anillo_, 270);
        lv_arc_set_bg_angles(abo_anillo_, 0, 360);
        lv_arc_set_range(abo_anillo_, 0, 1000);
        lv_obj_remove_style(abo_anillo_, nullptr, LV_PART_KNOB);
        lv_obj_remove_flag(abo_anillo_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_pad_all(abo_anillo_, 0, 0);
        lv_obj_set_style_arc_width(abo_anillo_, 5, LV_PART_MAIN);
        lv_obj_set_style_arc_width(abo_anillo_, 5, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(abo_anillo_, lv_color_hex(0x2A2F36), LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(abo_anillo_, true, LV_PART_INDICATOR);
    }
    lv_obj_set_style_arc_color(abo_anillo_, lv_color_hex(color), LV_PART_INDICATOR);
    lv_arc_set_value(abo_anillo_, milesimas > 1000 ? 1000 : milesimas);
    lv_obj_remove_flag(abo_anillo_, LV_OBJ_FLAG_HIDDEN);
}

// ---------------------------------------------------------------------------------------------------------------
// Abo: pantallas descritas desde el computador. El robot solo sabe dibujar piezas simples y animarlas; qué pantalla
// se arma (reposo, carga de reportes, tareas…) lo decide el puente, así que una pantalla nueva no exige grabar el
// robot. Coordenadas en píxeles de la pantalla (0 a 239), siempre el centro de la pieza.
//   {"type":"abo_pantalla","id":"reposo","fondo":921878,"e":[ pieza, pieza, … ]}
//   t texto    {"k":"t","x","y","s":"17:42","f":48,"c":color,"al":"c|l|r","w":ancho máximo,"ld":1 (lo largo pasa corriendo)}
//   r caja     {"k":"r","x","y","w","h","rd":radio,"c":color,"o":opacidad 0-255,"b":grosor del borde (sin relleno)}
//   l línea    {"k":"l","p":[x1,y1,x2,y2,…],"w":grosor,"c":color}
//   a arco     {"k":"a","x","y","r":radio,"w":grosor,"v":0-1000,"c":color,"bg":color del riel,"ini":grados,"lar":grados}
//   b barra    {"k":"b","x","y","w","h","v":0-1000,"c":color,"bg":color,"br":1 con brillo que la recorre}
//   i imagen   {"k":"i","x","y","n":"abo_mini","n2":"abo_mini_c" (pestañea con esta),"o":opacidad,"z":escala (256 = 1)}
//   v Abo viva {"k":"v","x","y","h":"normal|atenta|piensa|sueno|dormida|curiosa","lb":1 (libre: juega sola seguido), "ac":"paraguas|bufanda|lentes" (un accesorio encima, que se mueve con ella), "so":1 (sin ojos: los tapan los lentes), "z":333 (mediana) o 422 (a toda la pantalla): hay un cuerpo y caras h_/g_ dibujados a cada escala,
//               "n":"loving" (una cara fija en vez de la viva), "an":"guino|lados|ronda|pregunta|sorpresa|bizca|juega|arriba|desconfia"}
//              El robot le mueve los ojos solo: el computador da el ánimo y, con "ag", le pide un número.
// Animaciones nuevas: "cae" (cualquier pieza: gotas) y "sube" (un texto largo que pasa de abajo hacia arriba).
// Comunes: "oc":1 oculta la pieza; "an" la anima: flota, late, gira (arcos), entra, asoma, salta, tiembla y, solo
// imágenes, baila, respira y crece. "ag": un número; cada vez que cambia, la pieza corta lo que hacía y repite "an"
// (así el computador le pide un gesto a una pieza que ya está en pantalla).
namespace {
int AboNum(const cJSON* o, const char* clave, int defecto) {
    auto v = cJSON_GetObjectItem(o, clave);
    return cJSON_IsNumber(v) ? (int)v->valuedouble : defecto;
}
const char* AboTxt(const cJSON* o, const char* clave, const char* defecto) {
    auto v = cJSON_GetObjectItem(o, clave);
    return cJSON_IsString(v) ? v->valuestring : defecto;
}
const lv_font_t* AboFuente(int tamano, const lv_font_t* normal) {
#if LV_FONT_MONTSERRAT_48
    if (tamano >= 40) return &lv_font_montserrat_48;
#endif
#if LV_FONT_MONTSERRAT_28
    if (tamano >= 24) return &lv_font_montserrat_28;
#endif
    return normal;
}
void AboAnimarValor(lv_obj_t* obj, int desde, int hasta, lv_anim_exec_xcb_t cb) {
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_values(&a, desde, hasta);
    lv_anim_set_duration(&a, 600);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}
void AboAnimar(lv_obj_t* obj, const char* cual, char tipo) {
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    if (strcmp(cual, "flota") == 0) {
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_obj_set_style_translate_y(static_cast<lv_obj_t*>(o), v, 0); });
        lv_anim_set_values(&a, 0, -4);
        lv_anim_set_duration(&a, 1500);
        lv_anim_set_playback_duration(&a, 1500);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    } else if (strcmp(cual, "late") == 0) {
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_obj_set_style_opa(static_cast<lv_obj_t*>(o), (lv_opa_t)v, 0); });
        lv_anim_set_values(&a, 255, 80);
        lv_anim_set_duration(&a, 500);
        lv_anim_set_playback_duration(&a, 500);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    } else if (strcmp(cual, "gira") == 0 && tipo == 'a') {
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_arc_set_rotation(static_cast<lv_obj_t*>(o), v); });
        lv_anim_set_values(&a, 0, 360);
        lv_anim_set_duration(&a, 1600);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    } else if (strcmp(cual, "entra") == 0) {
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) {
            lv_obj_set_style_translate_y(static_cast<lv_obj_t*>(o), v, 0);
            lv_obj_set_style_opa(static_cast<lv_obj_t*>(o), (lv_opa_t)(255 - v * 255 / 30), 0);
        });
        lv_anim_set_values(&a, 30, 0);
        lv_anim_set_duration(&a, 380);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    } else if (strcmp(cual, "asoma") == 0) {            // sube desde abajo y se pasa un poco antes de quedar
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_obj_set_style_translate_y(static_cast<lv_obj_t*>(o), v, 0); });
        lv_anim_set_values(&a, 46, 0);
        lv_anim_set_duration(&a, 520);
        lv_anim_set_path_cb(&a, lv_anim_path_overshoot);
    } else if (strcmp(cual, "salta") == 0) {            // dos saltitos
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_obj_set_style_translate_y(static_cast<lv_obj_t*>(o), v, 0); });
        lv_anim_set_values(&a, 0, -16);
        lv_anim_set_duration(&a, 210);
        lv_anim_set_playback_duration(&a, 250);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_set_repeat_count(&a, 2);
    } else if (strcmp(cual, "tiembla") == 0) {          // un temblor corto, de lado a lado
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_obj_set_style_translate_x(static_cast<lv_obj_t*>(o), v, 0); });
        lv_anim_set_values(&a, 0, 5);
        lv_anim_set_duration(&a, 55);
        lv_anim_set_playback_duration(&a, 55);
        lv_anim_set_repeat_count(&a, 8);
    } else if (strcmp(cual, "baila") == 0 && tipo == 'i') {     // se mece de un lado a otro
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_image_set_rotation(static_cast<lv_obj_t*>(o), v); });
        lv_anim_set_values(&a, -90, 90);
        lv_anim_set_duration(&a, 380);
        lv_anim_set_playback_duration(&a, 380);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    } else if (strcmp(cual, "respira") == 0 && tipo == 'i') {   // se infla apenas, lento: dormida
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_image_set_scale(static_cast<lv_obj_t*>(o), v); });
        lv_anim_set_values(&a, 256, 274);
        lv_anim_set_duration(&a, 1900);
        lv_anim_set_playback_duration(&a, 1900);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    } else if (strcmp(cual, "crece") == 0 && tipo == 'i') {     // aparece creciendo y se pasa un poco
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_image_set_scale(static_cast<lv_obj_t*>(o), v); });
        lv_anim_set_values(&a, 90, 256);
        lv_anim_set_duration(&a, 460);
        lv_anim_set_path_cb(&a, lv_anim_path_overshoot);
    } else if (strcmp(cual, "cae") == 0) {              // cae de arriba a abajo sin parar: las gotas de lluvia
        lv_obj_update_layout(obj);
        int x = lv_obj_get_x(obj);
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_obj_set_style_translate_y(static_cast<lv_obj_t*>(o), v, 0); });
        lv_anim_set_values(&a, 0, 262);
        lv_anim_set_duration(&a, 620 + (uint32_t)(x * 53 % 420));
        lv_anim_set_delay(&a, (uint32_t)(x * 97 % 700));
        lv_anim_set_repeat_delay(&a, (uint32_t)(x * 31 % 260));
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    } else if (strcmp(cual, "sube") == 0 && tipo == 't') {     // un texto largo que pasa de abajo hacia arriba, y vuelve a empezar
        lv_obj_update_layout(obj);
        int arriba = lv_obj_get_y(obj), alto = lv_obj_get_height(obj);
        int desde = 238 - arriba, hasta = 50 - (arriba + alto);
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_obj_set_style_translate_y(static_cast<lv_obj_t*>(o), v, 0); });
        lv_anim_set_values(&a, desde, hasta);
        lv_anim_set_duration(&a, (uint32_t)(desde - hasta) * 1000 / 24);       // 24 píxeles por segundo
        lv_anim_set_repeat_delay(&a, 500);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    } else {
        return;
    }
    lv_anim_start(&a);
}
// Corta lo que la pieza estuviera haciendo y la deja en su sitio, lista para otro gesto.
void AboDetener(lv_obj_t* obj, char tipo, int opacidad, int escala) {
    lv_anim_delete(obj, nullptr);
    lv_obj_set_style_translate_x(obj, 0, 0);
    lv_obj_set_style_translate_y(obj, 0, 0);
    lv_obj_set_style_opa(obj, (lv_opa_t)opacidad, 0);
    if (tipo == 'i') {
        lv_image_set_rotation(obj, 0);
        lv_image_set_scale(obj, escala);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Abo viva (pieza "v"): el cuerpo es una imagen sin ojos y los ojos son dos piezas aparte que el robot mueve solo,
// a 30 cuadros por segundo: pestañea a destiempo, mira para los lados, se queda pensando, juega. El computador solo
// le dice el ánimo ("h"), si está libre para jugar ("lb") y, cuando quiere, un número ("an" + "ag").
// Todo se calcula con metas y un acercamiento suave: nada salta de un cuadro al otro.
enum { V_GX, V_GY, V_HI, V_HD, V_WI, V_WD, V_CONV, V_N };          // mirada x, y; alto y ancho de cada ojo (‰); bizquera
enum { H_NORMAL, H_ATENTA, H_PIENSA, H_SUENO, H_DORMIDA, H_CURIOSA };
enum { N_NADA = -1, N_GUINO, N_LADOS, N_RONDA, N_PREGUNTA, N_SORPRESA, N_BIZCA, N_JUEGA, N_ARRIBA, N_DESCONFIA, N_TOTAL };
const int kVivaDura[N_TOTAL] = { 460, 2700, 1900, 2600, 1400, 1700, 3800, 2000, 2200 };
const char* const kVivaNombre[N_TOTAL] = { "guino", "lados", "ronda", "pregunta", "sorpresa", "bizca", "juega", "arriba", "desconfia" };
struct AboViva {
    lv_obj_t* panel; lv_obj_t* caja; lv_obj_t* cuerpo; lv_obj_t* ojo[2]; lv_obj_t* cara; lv_obj_t* signo;
    lv_timer_t* reloj;
    int cur[V_N]; int tgt[V_N];           // de píxeles x16 (mirada, bizquera) y milésimas (tamaños)
    int humor; bool libre; bool estatica;
    uint32_t t_parp; uint32_t parp_ini; uint32_t t_mirada; uint32_t t_num; uint32_t num_ini;
    int num;
    int ult[2][4]; int ult_cuerpo[2];
    lv_obj_t* acc; bool sin_ojos;                 // el accesorio puesto encima (paraguas, lentes) y si tapa los ojos
    int z; const lv_image_dsc_t* cuerpos[3];      // la escala (256 = normal) y el cuerpo normal, el mediano y el grande
};
const int kVivaCX = 120, kVivaCY = 120;           // el centro del cuerpo dentro de su caja (240 x 240)
const int kOjoDX[2] = { -24, 23 }, kOjoDY = 17, kOjoW = 33, kOjoH = 42;

int Azar(int desde, int hasta) { return desde + (int)(esp_random() % (uint32_t)(hasta - desde + 1)); }
int Seno(int grados) { return (int)lv_trigo_sin((int16_t)(grados % 360)); }      // de -32767 a 32767

void AboVivaMirada(AboViva* v, uint32_t ahora) {
    // A dónde mira cuando nadie le pide nada, según el ánimo
    int gx = 0, gy = 0, espera = Azar(700, 2600);
    switch (v->humor) {
        case H_ATENTA:  gx = Azar(-3, 3); gy = Azar(-2, 1); espera = Azar(900, 2200); break;
        case H_PIENSA:  { int cual = Azar(0, 3); gx = cual == 0 ? 11 : cual == 1 ? -10 : cual == 2 ? 6 : 13; gy = cual == 2 ? -12 : -9; espera = Azar(900, 2400); break; }
        case H_SUENO:   gx = Azar(-4, 4); gy = Azar(3, 7); espera = Azar(1800, 4200); break;
        case H_DORMIDA: gx = 0; gy = 7; espera = 4000; break;
        case H_CURIOSA: gx = Azar(0, 1) ? Azar(9, 16) : -Azar(9, 16); gy = Azar(-6, 2); espera = Azar(800, 1900); break;
        default:
            if (Azar(0, 99) < 45) { gx = Azar(-4, 4); gy = Azar(-2, 2); }           // al frente, con un temblorcito
            else { gx = Azar(-17, 17); gy = Azar(-9, 6); espera = Azar(500, 1700); }  // una mirada a otra parte
            break;
    }
    v->tgt[V_GX] = gx * 16; v->tgt[V_GY] = gy * 16;
    v->t_mirada = ahora + espera;
}
void AboVivaBase(AboViva* v) {
    // El tamaño de los ojos en reposo, según el ánimo
    int hi = 1000, hd = 1000, w = 1000;
    switch (v->humor) {
        case H_ATENTA:  hi = hd = 1090; w = 1040; break;
        case H_PIENSA:  hi = hd = 900; break;
        case H_SUENO:   hi = hd = 520; break;
        case H_DORMIDA: hi = hd = 95; w = 1040; break;
        case H_CURIOSA: hi = 870; hd = 1130; break;
        default: break;
    }
    v->tgt[V_HI] = hi; v->tgt[V_HD] = hd; v->tgt[V_WI] = v->tgt[V_WD] = w; v->tgt[V_CONV] = 0;
}
void AboVivaNumero(AboViva* v, int cual, uint32_t ahora) {
    if (v->signo != nullptr) lv_obj_add_flag(v->signo, LV_OBJ_FLAG_HIDDEN);
    v->num = cual; v->num_ini = ahora;
}
void AboVivaTic(lv_timer_t* reloj) {
    auto v = static_cast<AboViva*>(lv_timer_get_user_data(reloj));
    if (v->estatica || lv_obj_has_flag(v->panel, LV_OBJ_FLAG_HIDDEN) || lv_obj_has_flag(v->caja, LV_OBJ_FLAG_HIDDEN)) return;
    uint32_t ahora = lv_tick_get();
    int suavidad = 5;                                   // de 16: cuánto se acerca a la meta en cada cuadro
    if (v->num != N_NADA) {
        int e = (int)(ahora - v->num_ini);
        AboVivaBase(v);
        switch (v->num) {
            case N_GUINO:     v->tgt[V_HD] = e < 300 ? 70 : 1000; v->tgt[V_HI] = 1060; suavidad = 8; break;
            case N_LADOS:     v->tgt[V_GX] = (e < 950 ? -17 : e < 2000 ? 17 : 0) * 16; v->tgt[V_GY] = -16; break;
            case N_RONDA:     v->tgt[V_GX] = 16 * Seno(e * 360 / 950 + 90) / 2048; v->tgt[V_GY] = 9 * Seno(e * 360 / 950) / 2048; suavidad = 9; break;
            case N_PREGUNTA:  v->tgt[V_GX] = -9 * 16; v->tgt[V_GY] = -10 * 16; v->tgt[V_HI] = 780; v->tgt[V_HD] = 1160;
                              if (v->signo != nullptr && e > 250) lv_obj_remove_flag(v->signo, LV_OBJ_FLAG_HIDDEN);
                              break;
            case N_SORPRESA:  if (e < 950) { v->tgt[V_HI] = v->tgt[V_HD] = 1230; v->tgt[V_WI] = v->tgt[V_WD] = 1150; v->tgt[V_GY] = -32; v->tgt[V_GX] = 0; }
                              suavidad = 9; break;
            case N_BIZCA:     if (e < 1300) { v->tgt[V_CONV] = 9 * 16; v->tgt[V_GY] = 3 * 16; v->tgt[V_GX] = 0; v->tgt[V_HI] = v->tgt[V_HD] = 940; } break;
            case N_JUEGA:     {   // sigue con la vista una pelotita que rebota
                              int rebote = Seno(e * 360 / 640); if (rebote < 0) rebote = -rebote;
                              v->tgt[V_GX] = 17 * Seno(e * 360 / 1280) / 2048; v->tgt[V_GY] = 4 * 16 - 13 * rebote / 2048;
                              v->tgt[V_HI] = v->tgt[V_HD] = 1060; suavidad = 9; break; }
            case N_ARRIBA:    v->tgt[V_GY] = -12 * 16; v->tgt[V_GX] = (e < 900 ? -6 : 9) * 16; v->tgt[V_HI] = v->tgt[V_HD] = 1050; break;
            case N_DESCONFIA: v->tgt[V_HI] = v->tgt[V_HD] = 420; v->tgt[V_GX] = (e < 1000 ? 14 : -14) * 16; v->tgt[V_GY] = 16; break;
        }
        if (e >= kVivaDura[v->num]) {
            AboVivaNumero(v, N_NADA, ahora);
            AboVivaBase(v);
            v->t_mirada = ahora;
        }
    } else {
        AboVivaBase(v);
        if ((int32_t)(ahora - v->t_mirada) >= 0) AboVivaMirada(v, ahora);
        if (v->humor != H_DORMIDA && v->humor != H_SUENO && (int32_t)(ahora - v->t_num) >= 0) {
            // por su cuenta: un número cada tanto; libre (a pantalla completa) juega mucho más seguido
            static const int sola[] = { N_LADOS, N_GUINO, N_ARRIBA, N_PREGUNTA, N_RONDA, N_JUEGA, N_BIZCA, N_DESCONFIA, N_LADOS, N_GUINO };
            if (v->humor == H_NORMAL || v->humor == H_CURIOSA) AboVivaNumero(v, sola[Azar(0, 9)], ahora);
            v->t_num = ahora + (v->libre ? Azar(3200, 7500) : Azar(11000, 24000));
        }
    }
    // el pestañeo, a destiempo y a veces doble
    int cierra = v->humor == H_SUENO ? 170 : 80, abre = v->humor == H_SUENO ? 280 : 130;
    if (v->humor != H_DORMIDA && (int32_t)(ahora - v->t_parp) >= 0) {
        v->parp_ini = ahora;
        v->t_parp = ahora + (Azar(0, 99) < 14 ? 340 : (uint32_t)Azar(1700, 5200));
    }
    int e = (int)(ahora - v->parp_ini), parp = 1000;
    if (e < cierra) parp = 1000 - 930 * e / cierra;
    else if (e < cierra + abre) parp = 70 + 930 * (e - cierra) / abre;
    for (int i = 0; i < V_N; i++) {
        int falta = v->tgt[i] - v->cur[i];
        if (falta > -3 && falta < 3) v->cur[i] = v->tgt[i];
        else v->cur[i] += falta * suavidad / 16;
    }
    // respira: sube y baja apenas (dormida, más hondo y más lento)
    // El cuerpo se mece todo el tiempo: sube y baja (más hondo y lento dormida) y se ladea apenas, a otro compás,
    // para que la silueta no se quede quieta entre un gesto y otro.
    int periodo = v->humor == H_DORMIDA ? 4600 : 2800;
    int resp = (v->humor == H_DORMIDA ? 5 : 4) * v->z / 256 * Seno((int)(ahora % periodo) * 360 / periodo) / 32767;
    int mece = v->humor == H_DORMIDA ? 0 : 3 * v->z / 256 * Seno((int)(ahora % 4300) * 360 / 4300) / 32767;
    const int S = v->z;
    int gx = v->cur[V_GX] * 3 / 64 * S / 256, gy = v->cur[V_GY] * 3 / 64 * S / 256;      // el cuerpo es angosto: la mirada llega hasta 12 píxeles
    int cx = kVivaCX + mece + gx / 3, cy = kVivaCY + resp + gy / 4;       // y acompaña a la mirada
    if (cx != v->ult_cuerpo[0] || cy != v->ult_cuerpo[1]) {
        v->ult_cuerpo[0] = cx; v->ult_cuerpo[1] = cy;
        lv_obj_set_pos(v->cuerpo, cx - lv_obj_get_width(v->cuerpo) / 2, cy - lv_obj_get_height(v->cuerpo) / 2);
        if (v->signo != nullptr) lv_obj_set_pos(v->signo, cx + 62 * S / 256, cy - 58 * S / 256);
        lv_obj_set_pos(v->acc, cx - 120, cy - 120);          // el accesorio va pegado al cuerpo (mismo lienzo de 240)
    }
    for (int i = 0; i < 2; i++) {
        int lado = i == 0 ? -1 : 1;
        int w = kOjoW * v->cur[V_WI + i] / 1000 * S / 256;
        int h = kOjoH * v->cur[V_HI + i] / 1000 * parp / 1000 * S / 256;
        if (h < 4 * S / 256) h = 4 * S / 256;
        int x = cx + (kOjoDX[i] * S + (i == 0 ? -128 : 128)) / 256 + gx - lado * v->cur[V_CONV] * S / 4096 - w / 2;
        int y = cy + kOjoDY * S / 256 + gy - h / 2;
        if (x != v->ult[i][0] || y != v->ult[i][1] || w != v->ult[i][2] || h != v->ult[i][3]) {
            v->ult[i][0] = x; v->ult[i][1] = y; v->ult[i][2] = w; v->ult[i][3] = h;
            lv_obj_set_pos(v->ojo[i], x, y);
            lv_obj_set_size(v->ojo[i], w, h);
            int radio = (h < w ? h : w) / 2;                    // ovalados, como en el dibujo
            lv_obj_set_style_radius(v->ojo[i], radio, 0);
        }
    }
}
bool AboVivaGesto(AboViva* v, const char* nombre) {
    for (int i = 0; i < N_TOTAL; i++) {
        if (strcmp(nombre, kVivaNombre[i]) == 0) {
            if (!v->estatica) AboVivaNumero(v, i, lv_tick_get());
            return true;
        }
    }
    return false;
}
void AboVivaPoner(AboViva* v, const cJSON* e, const lv_image_dsc_t* cara, int escala_cara, const lv_image_dsc_t* acc) {
    // el ánimo, si está libre para jugar y, si viene una cara fija ("n"), esa en vez de la viva
    const char* h = AboTxt(e, "h", "");
    int humor = strcmp(h, "atenta") == 0 ? H_ATENTA : strcmp(h, "piensa") == 0 ? H_PIENSA : strcmp(h, "sueno") == 0 ? H_SUENO
              : strcmp(h, "dormida") == 0 ? H_DORMIDA : strcmp(h, "curiosa") == 0 ? H_CURIOSA : H_NORMAL;
    if (humor != v->humor) { v->humor = humor; v->t_mirada = lv_tick_get(); }
    bool libre = AboNum(e, "lb", 0) != 0;
    if (libre != v->libre) { v->libre = libre; v->t_num = lv_tick_get() + (uint32_t)(libre ? 1500 : 12000); }
    int z = AboNum(e, "z", 256);
    if (z != v->z) {                              // otra escala: el cuerpo que corresponde y todo se recalcula
        v->z = z;
        int cual = z >= 400 ? 2 : z >= 300 ? 1 : 0;
        lv_image_set_src(v->cuerpo, v->cuerpos[v->cuerpos[cual] != nullptr ? cual : 0]);
        lv_obj_update_layout(v->cuerpo);
        v->ult_cuerpo[0] = -999;
        v->ult[0][0] = v->ult[1][0] = -999;
    }
    bool estatica = cara != nullptr;
    if (estatica) { lv_image_set_src(v->cara, cara); lv_image_set_scale(v->cara, escala_cara); }
    if (estatica && !v->estatica) v->num = N_NADA;
    v->estatica = estatica;
    v->sin_ojos = AboNum(e, "so", 0) != 0;
    auto ver = [](lv_obj_t* o, bool si) { if (si) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN); };
    bool hay_acc = !estatica && acc != nullptr;
    if (hay_acc) lv_image_set_src(v->acc, acc);
    ver(v->cara, estatica);
    ver(v->cuerpo, !estatica);
    ver(v->ojo[0], !estatica && !v->sin_ojos);
    ver(v->ojo[1], !estatica && !v->sin_ojos);
    ver(v->acc, hay_acc);
    if (estatica && v->signo != nullptr) lv_obj_add_flag(v->signo, LV_OBJ_FLAG_HIDDEN);
}
std::shared_ptr<AboViva> AboVivaCrear(lv_obj_t* panel, const lv_image_dsc_t* cuerpo, const lv_image_dsc_t* mediano, const lv_image_dsc_t* grande, const lv_font_t* letra) {
    auto v = std::make_shared<AboViva>();
    memset(v.get(), 0, sizeof(AboViva));
    v->panel = panel;
    v->caja = lv_obj_create(panel);
    lv_obj_remove_style_all(v->caja);
    lv_obj_set_size(v->caja, 240, 240);
    v->z = 256; v->cuerpos[0] = cuerpo; v->cuerpos[1] = mediano; v->cuerpos[2] = grande;
    lv_obj_remove_flag(v->caja, LV_OBJ_FLAG_SCROLLABLE);
    v->cuerpo = lv_image_create(v->caja);
    lv_image_set_src(v->cuerpo, cuerpo);
    for (int i = 0; i < 2; i++) {
        v->ojo[i] = lv_obj_create(v->caja);
        lv_obj_remove_style_all(v->ojo[i]);
        lv_obj_set_style_bg_color(v->ojo[i], lv_color_hex(0x181B1F), 0);
        lv_obj_set_style_bg_opa(v->ojo[i], LV_OPA_COVER, 0);
        lv_obj_remove_flag(v->ojo[i], LV_OBJ_FLAG_CLICKABLE);
    }
    v->acc = lv_image_create(v->caja);
    lv_obj_add_flag(v->acc, LV_OBJ_FLAG_HIDDEN);
    v->signo = lv_label_create(v->caja);
    lv_obj_set_style_text_font(v->signo, letra, 0);
    lv_obj_set_style_text_color(v->signo, lv_color_hex(0x5BC8F5), 0);
    lv_label_set_text(v->signo, "?");
    lv_obj_add_flag(v->signo, LV_OBJ_FLAG_HIDDEN);
    v->cara = lv_image_create(v->caja);
    lv_obj_center(v->cara);
    lv_obj_add_flag(v->cara, LV_OBJ_FLAG_HIDDEN);
    v->num = N_NADA;
    v->ult_cuerpo[0] = -999;
    v->ult[0][0] = v->ult[1][0] = -999;
    for (int i = V_HI; i <= V_WD; i++) v->cur[i] = v->tgt[i] = 1000;
    uint32_t ahora = lv_tick_get();
    v->t_parp = ahora + 1200; v->parp_ini = ahora - 5000; v->t_mirada = ahora + 600; v->t_num = ahora + 9000;
    v->reloj = lv_timer_create(AboVivaTic, 33, v.get());
    return v;
}
}  // namespace

bool LcdDisplay::AboPantallaVisible() {
    DisplayLockGuard lock(this);
    return abo_panel_ != nullptr && !lv_obj_has_flag(abo_panel_, LV_OBJ_FLAG_HIDDEN);
}

void LcdDisplay::AboActualizarPieza(AboPieza& p, const void* pieza_v, bool nueva) {
    auto e = static_cast<const cJSON*>(pieza_v);
    int x = AboNum(e, "x", 120), y = AboNum(e, "y", 120);
    uint32_t color = (uint32_t)AboNum(e, "c", 0xFFFFFF);
    switch (p.tipo) {
        case 't': {
            const char* s = AboTxt(e, "s", "");
            if (nueva || strcmp(lv_label_get_text(p.obj), s) != 0) {
                lv_label_set_text(p.obj, s);
                if (!nueva && AboNum(e, "fd", 0)) {      // "fd":1: el texto nuevo aparece desvaneciéndose
                    AboAnimar(p.obj, "entra", 't');
                }
            }
            lv_obj_set_style_text_color(p.obj, lv_color_hex(color), 0);
            const char* al = AboTxt(e, "al", "c");
            if (al[0] == 'l') lv_obj_align(p.obj, LV_ALIGN_LEFT_MID, x, y - height_ / 2);
            else if (al[0] == 'r') lv_obj_align(p.obj, LV_ALIGN_RIGHT_MID, x - width_, y - height_ / 2);
            else lv_obj_align(p.obj, LV_ALIGN_CENTER, x - width_ / 2, y - height_ / 2);
            break;
        }
        case 'r': {
            int borde = AboNum(e, "b", 0);
            lv_obj_set_size(p.obj, AboNum(e, "w", 10), AboNum(e, "h", 10));
            lv_obj_set_style_radius(p.obj, AboNum(e, "rd", 0), 0);
            if (borde > 0) {
                lv_obj_set_style_bg_opa(p.obj, LV_OPA_TRANSP, 0);
                lv_obj_set_style_border_width(p.obj, borde, 0);
                lv_obj_set_style_border_color(p.obj, lv_color_hex(color), 0);
                lv_obj_set_style_border_opa(p.obj, (lv_opa_t)AboNum(e, "o", 255), 0);
            } else {
                lv_obj_set_style_border_width(p.obj, 0, 0);
                lv_obj_set_style_bg_color(p.obj, lv_color_hex(color), 0);
                lv_obj_set_style_bg_opa(p.obj, (lv_opa_t)AboNum(e, "o", 255), 0);
            }
            lv_obj_align(p.obj, LV_ALIGN_CENTER, x - width_ / 2, y - height_ / 2);
            break;
        }
        case 'l': {
            lv_obj_set_style_line_color(p.obj, lv_color_hex(color), 0);
            lv_obj_set_style_line_width(p.obj, AboNum(e, "w", 4), 0);
            break;
        }
        case 'a': {
            int valor = AboNum(e, "v", 0);
            lv_obj_set_style_arc_color(p.obj, lv_color_hex(color), LV_PART_INDICATOR);
            if (nueva) {
                lv_arc_set_value(p.obj, valor);
            } else if (valor != p.valor) {
                AboAnimarValor(p.obj, p.valor, valor, [](void* o, int32_t v) { lv_arc_set_value(static_cast<lv_obj_t*>(o), v); });
            }
            p.valor = valor;
            break;
        }
        case 'b': {
            int valor = AboNum(e, "v", 0);
            lv_obj_set_style_bg_color(p.obj, lv_color_hex(color), LV_PART_INDICATOR);
            if (nueva || valor != p.valor) {
                lv_bar_set_value(p.obj, valor, nueva ? LV_ANIM_OFF : LV_ANIM_ON);
            }
            p.valor = valor;
            break;
        }
        case 'i': {
            // otra imagen en la misma pieza (el ícono del dato que toca): p.valor recuerda cuál se muestra.
            // No aplica a las que pestañean, que alternan solas entre sus dos imágenes.
            const char* nombre = AboTxt(e, "n", "");
            int huella = 0;
            for (const char* c = nombre; *c; c++) huella = huella * 31 + *c;
            if (!nueva && huella != p.valor) {
                auto caras = static_cast<LvglTheme*>(current_theme_)->emoji_collection();
                auto imagen = caras != nullptr ? caras->GetEmojiImage(nombre) : nullptr;
                if (imagen != nullptr) {
                    if (p.par != nullptr) {      // la que pestañea: cambia la cara y con qué cierra los ojos
                        auto cerrada = caras->GetEmojiImage(AboTxt(e, "n2", ""));
                        p.par->abierta = imagen->image_dsc();
                        p.par->cerrada = cerrada != nullptr ? cerrada->image_dsc() : imagen->image_dsc();
                        p.par->cerrado = false;
                    }
                    lv_image_set_src(p.obj, imagen->image_dsc());
                }
            }
            p.valor = huella;
            lv_obj_set_style_opa(p.obj, (lv_opa_t)AboNum(e, "o", 255), 0);
            lv_obj_align(p.obj, LV_ALIGN_CENTER, x - width_ / 2, y - height_ / 2);
            break;
        }
    }
    if (p.tipo == 'v' && p.viva != nullptr) {
        const char* fija = AboTxt(e, "n", "");
        auto caras = static_cast<LvglTheme*>(current_theme_)->emoji_collection();
        // La cara fija, dibujada a ese tamaño si existe (g_ a toda la pantalla, h_ mediana); si no, la chica estirada
        int z = AboNum(e, "z", 256), escala_cara = 256;
        const LvglImage* imagen = nullptr;
        if (fija[0] != 0 && caras != nullptr) {
            std::string nombre(fija);
            if (z >= 400) imagen = caras->GetEmojiImage(("g_" + nombre).c_str());
            if (imagen == nullptr && z >= 300) imagen = caras->GetEmojiImage(("h_" + nombre).c_str());
            if (imagen == nullptr) { imagen = caras->GetEmojiImage(fija); escala_cara = z; }
        }
        const char* ac = AboTxt(e, "ac", "");
        const LvglImage* acc = nullptr;
        if (ac[0] != 0 && caras != nullptr && z >= 300) acc = caras->GetEmojiImage((std::string("acc_") + ac + (z >= 400 ? "_g" : "_m")).c_str());
        AboVivaPoner(static_cast<AboViva*>(p.viva), e, imagen != nullptr ? imagen->image_dsc() : nullptr, escala_cara,
                     acc != nullptr ? acc->image_dsc() : nullptr);
        lv_obj_align(p.obj, LV_ALIGN_CENTER, x - width_ / 2, y - height_ / 2);
    }
    if (AboNum(e, "oc", 0)) lv_obj_add_flag(p.obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(p.obj, LV_OBJ_FLAG_HIDDEN);
}

void LcdDisplay::AboCrearPieza(const void* pieza_v) {
    auto e = static_cast<const cJSON*>(pieza_v);
    const char* k = AboTxt(e, "k", "");
    AboPieza p = { k[0], nullptr, 0, AboNum(e, "ag", 0), nullptr };
    auto normal = static_cast<LvglTheme*>(current_theme_)->text_font()->font();
    switch (p.tipo) {
        case 't': {
            p.obj = lv_label_create(abo_panel_);
            lv_obj_set_style_text_font(p.obj, AboFuente(AboNum(e, "f", 16), normal), 0);
            int ancho = AboNum(e, "w", 0);
            if (ancho > 0) {
                lv_obj_set_width(p.obj, ancho);
                // "ld":1: si no cabe, pasa corriendo (un titular); si no, se corta con puntos
                lv_label_set_long_mode(p.obj, AboNum(e, "ld", 0) ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
                char al = AboTxt(e, "al", "c")[0];
                lv_obj_set_style_text_align(p.obj, al == 'l' ? LV_TEXT_ALIGN_LEFT : al == 'r' ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_CENTER, 0);
            }
            break;
        }
        case 'r': {
            p.obj = lv_obj_create(abo_panel_);
            lv_obj_remove_style_all(p.obj);
            lv_obj_remove_flag(p.obj, LV_OBJ_FLAG_SCROLLABLE);
            break;
        }
        case 'l': {
            auto pts = cJSON_GetObjectItem(e, "p");
            int n = cJSON_IsArray(pts) ? cJSON_GetArraySize(pts) / 2 : 0;
            if (n < 2) return;
            auto puntos = std::make_unique<lv_point_precise_t[]>(n);
            for (int i = 0; i < n; i++) {
                puntos[i].x = (lv_value_precise_t)cJSON_GetArrayItem(pts, i * 2)->valuedouble;
                puntos[i].y = (lv_value_precise_t)cJSON_GetArrayItem(pts, i * 2 + 1)->valuedouble;
            }
            p.obj = lv_line_create(abo_panel_);
            lv_line_set_points(p.obj, puntos.get(), n);
            lv_obj_set_style_line_rounded(p.obj, true, 0);
            lv_obj_set_pos(p.obj, 0, 0);
            abo_puntos_.push_back(std::move(puntos));
            break;
        }
        case 'a': {
            int radio = AboNum(e, "r", 110), grosor = AboNum(e, "w", 8);
            p.obj = lv_arc_create(abo_panel_);
            lv_obj_set_size(p.obj, radio * 2, radio * 2);
            lv_obj_align(p.obj, LV_ALIGN_CENTER, AboNum(e, "x", 120) - width_ / 2, AboNum(e, "y", 120) - height_ / 2);
            lv_arc_set_rotation(p.obj, AboNum(e, "ini", 270));
            lv_arc_set_bg_angles(p.obj, 0, AboNum(e, "lar", 360));
            lv_arc_set_range(p.obj, 0, 1000);
            lv_obj_remove_style(p.obj, nullptr, LV_PART_KNOB);
            lv_obj_remove_flag(p.obj, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_style_pad_all(p.obj, 0, 0);
            lv_obj_set_style_arc_width(p.obj, grosor, LV_PART_MAIN);
            lv_obj_set_style_arc_width(p.obj, grosor, LV_PART_INDICATOR);
            lv_obj_set_style_arc_rounded(p.obj, true, LV_PART_INDICATOR);
            int riel = AboNum(e, "bg", -1);
            if (riel >= 0) lv_obj_set_style_arc_color(p.obj, lv_color_hex((uint32_t)riel), LV_PART_MAIN);
            else lv_obj_set_style_arc_opa(p.obj, LV_OPA_TRANSP, LV_PART_MAIN);
            break;
        }
        case 'b': {
            int alto = AboNum(e, "h", 16);
            p.obj = lv_bar_create(abo_panel_);
            lv_obj_set_size(p.obj, AboNum(e, "w", 150), alto);
            lv_obj_align(p.obj, LV_ALIGN_CENTER, AboNum(e, "x", 120) - width_ / 2, AboNum(e, "y", 120) - height_ / 2);
            lv_bar_set_range(p.obj, 0, 1000);
            lv_obj_set_style_radius(p.obj, alto / 2, LV_PART_MAIN);
            lv_obj_set_style_radius(p.obj, alto / 2, LV_PART_INDICATOR);
            lv_obj_set_style_bg_color(p.obj, lv_color_hex((uint32_t)AboNum(e, "bg", 0x1F2630)), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(p.obj, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_bg_opa(p.obj, LV_OPA_COVER, LV_PART_INDICATOR);
            lv_obj_set_style_anim_duration(p.obj, 700, 0);
            lv_obj_set_style_clip_corner(p.obj, true, 0);
            lv_obj_remove_flag(p.obj, LV_OBJ_FLAG_SCROLLABLE);
            if (AboNum(e, "br", 0)) {        // un brillo que la recorre, para que no se vea pegada mientras espera
                lv_obj_t* brillo = lv_obj_create(p.obj);
                lv_obj_remove_style_all(brillo);
                lv_obj_set_size(brillo, 26, alto);
                lv_obj_set_style_bg_color(brillo, lv_color_hex(0xFFFFFF), 0);
                lv_obj_set_style_bg_opa(brillo, LV_OPA_30, 0);
                lv_anim_t a;
                lv_anim_init(&a);
                lv_anim_set_var(&a, brillo);
                lv_anim_set_exec_cb(&a, [](void* o, int32_t v) { lv_obj_set_x(static_cast<lv_obj_t*>(o), v); });
                lv_anim_set_values(&a, -30, AboNum(e, "w", 150) + 4);
                lv_anim_set_duration(&a, 1500);
                lv_anim_set_repeat_delay(&a, 300);
                lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
                lv_anim_start(&a);
            }
            break;
        }
        case 'i': {
            auto caras = static_cast<LvglTheme*>(current_theme_)->emoji_collection();
            auto abierta = caras != nullptr ? caras->GetEmojiImage(AboTxt(e, "n", "neutral")) : nullptr;
            if (abierta == nullptr) return;
            p.obj = lv_image_create(abo_panel_);
            lv_image_set_src(p.obj, abierta->image_dsc());
            lv_image_set_scale(p.obj, AboNum(e, "z", 256));
            auto cerrada = caras->GetEmojiImage(AboTxt(e, "n2", ""));
            if (cerrada != nullptr) {        // pestañea: cada tanto muestra la otra imagen un instante
                auto par = std::make_unique<AboParpadeo>(AboParpadeo{ p.obj, abierta->image_dsc(), cerrada->image_dsc(), false });
                p.par = par.get();
                lv_anim_t a;
                lv_anim_init(&a);
                lv_anim_set_var(&a, par.get());
                lv_anim_set_exec_cb(&a, [](void* v, int32_t valor) {
                    auto par = static_cast<AboParpadeo*>(v);
                    bool cerrar = valor > 960;
                    if (cerrar != par->cerrado) {
                        par->cerrado = cerrar;
                        lv_image_set_src(par->obj, cerrar ? par->cerrada : par->abierta);
                    }
                });
                lv_anim_set_values(&a, 0, 1000);
                lv_anim_set_duration(&a, 3600);
                lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
                lv_anim_start(&a);
                abo_parpadeos_.push_back(std::move(par));
            }
            break;
        }
        case 'v': {
            auto caras = static_cast<LvglTheme*>(current_theme_)->emoji_collection();
            auto cuerpo = caras != nullptr ? caras->GetEmojiImage("abo_cuerpo") : nullptr;
            if (cuerpo == nullptr) return;
            auto mediano = caras->GetEmojiImage("abo_cuerpo_m");
            auto grande = caras->GetEmojiImage("abo_cuerpo_g");
            auto viva = AboVivaCrear(abo_panel_, cuerpo->image_dsc(), mediano != nullptr ? mediano->image_dsc() : nullptr,
                                     grande != nullptr ? grande->image_dsc() : nullptr, AboFuente(28, normal));
            p.obj = viva->caja;
            p.viva = viva.get();
            abo_vivas_.push_back(viva);
            break;
        }
        default:
            return;
    }
    if (p.obj == nullptr) return;
    lv_obj_remove_flag(p.obj, LV_OBJ_FLAG_CLICKABLE);
    AboActualizarPieza(p, e, true);
    const char* an = AboTxt(e, "an", "");
    if (an[0] != 0 && !(p.viva != nullptr && AboVivaGesto(static_cast<AboViva*>(p.viva), an))) AboAnimar(p.obj, an, p.tipo);
    abo_piezas_.push_back(p);
}

void LcdDisplay::SetAboPantalla(const char* json) {
    cJSON* root = cJSON_Parse(json);
    DisplayLockGuard lock(this);
    const char* id = root != nullptr ? AboTxt(root, "id", "") : "";
    auto piezas = root != nullptr ? cJSON_GetObjectItem(root, "e") : nullptr;
    if (id[0] == 0 || !cJSON_IsArray(piezas)) {
        if (abo_panel_ != nullptr) lv_obj_add_flag(abo_panel_, LV_OBJ_FLAG_HIDDEN);
        if (root != nullptr) cJSON_Delete(root);
        return;
    }
    if (abo_panel_ == nullptr) {
        abo_panel_ = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(abo_panel_);
        lv_obj_set_size(abo_panel_, width_, height_);
        lv_obj_center(abo_panel_);
        lv_obj_set_style_bg_opa(abo_panel_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(abo_panel_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(abo_panel_, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_set_style_bg_color(abo_panel_, lv_color_hex((uint32_t)AboNum(root, "fondo", 0x0E1116)), 0);
    int n = cJSON_GetArraySize(piezas);
    bool misma = abo_panel_id_ == id && (int)abo_piezas_.size() == n;
    for (int i = 0; misma && i < n; i++) {
        misma = AboTxt(cJSON_GetArrayItem(piezas, i), "k", "")[0] == abo_piezas_[i].tipo;
    }
    if (misma) {
        for (int i = 0; i < n; i++) {
            auto e = cJSON_GetArrayItem(piezas, i);
            auto& p = abo_piezas_[i];
            AboActualizarPieza(p, e, false);
            int ag = AboNum(e, "ag", 0);
            if (ag != p.gesto) {             // cambió "ag": corta lo que hacía y hace el gesto que viene en "an"
                p.gesto = ag;
                AboDetener(p.obj, p.tipo, p.tipo == 'i' ? AboNum(e, "o", 255) : 255, AboNum(e, "z", 256));
                const char* an = AboTxt(e, "an", "");
                if (an[0] != 0 && !(p.viva != nullptr && AboVivaGesto(static_cast<AboViva*>(p.viva), an))) AboAnimar(p.obj, an, p.tipo);
            }
        }
    } else {
        for (auto& par : abo_parpadeos_) lv_anim_delete(par.get(), nullptr);
        for (auto& viva : abo_vivas_) lv_timer_delete(static_cast<AboViva*>(viva.get())->reloj);
        abo_vivas_.clear();
        lv_obj_clean(abo_panel_);
        abo_piezas_.clear();
        abo_puntos_.clear();
        abo_parpadeos_.clear();
        abo_panel_id_ = id;
        for (int i = 0; i < n && i < 48; i++) {
            AboCrearPieza(cJSON_GetArrayItem(piezas, i));
        }
        // si alguna pieza no se pudo crear, la próxima vez se arma de nuevo en vez de actualizar en el lugar
        if ((int)abo_piezas_.size() != n) abo_panel_id_.clear();
    }
    lv_obj_remove_flag(abo_panel_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(abo_panel_);
    if (abo_anillo_ != nullptr) lv_obj_move_foreground(abo_anillo_);
    cJSON_Delete(root);
}

void LcdDisplay::SetEmotion(const char* emotion) {
    // Stop any running GIF animation
    if (gif_controller_) {
        DisplayLockGuard lock(this);
        gif_controller_->Stop();
        gif_controller_.reset();
    }
    
    if (emoji_image_ == nullptr) {
        return;
    }

    auto emoji_collection = static_cast<LvglTheme*>(current_theme_)->emoji_collection();
    auto image = emoji_collection != nullptr ? emoji_collection->GetEmojiImage(emotion) : nullptr;
    if (image == nullptr) {
        const char* utf8 = font_awesome_get_utf8(emotion);
        if (utf8 != nullptr && emoji_label_ != nullptr) {
            DisplayLockGuard lock(this);
            lv_label_set_text(emoji_label_, utf8);
            lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }

    DisplayLockGuard lock(this);
    if (image->IsGif()) {
        // Create new GIF controller
        gif_controller_ = std::make_unique<LvglGif>(image->image_dsc());
        
        if (gif_controller_->IsLoaded()) {
            // Set up frame update callback
            gif_controller_->SetFrameCallback([this]() {
                lv_image_set_src(emoji_image_, gif_controller_->image_dsc());
            });
            
            // Set initial frame and start animation
            lv_image_set_src(emoji_image_, gif_controller_->image_dsc());
            gif_controller_->Start();
            
            // Show GIF, hide others
            lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
        } else {
            ESP_LOGE(TAG, "Failed to load GIF for emotion: %s", emotion);
            gif_controller_.reset();
        }
    } else {
        lv_image_set_src(emoji_image_, image->image_dsc());
        lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
    }

#if CONFIG_USE_WECHAT_MESSAGE_STYLE
    // Wechat message style中，如果emotion是neutral，则不显示
    uint32_t child_count = lv_obj_get_child_cnt(content_);
    if (strcmp(emotion, "neutral") == 0 && child_count > 0) {
        // Stop GIF animation if running
        if (gif_controller_) {
            gif_controller_->Stop();
            gif_controller_.reset();
        }
        
        lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
    }
#endif
}

void LcdDisplay::SetTheme(Theme* theme) {
    DisplayLockGuard lock(this);
    
    auto lvgl_theme = static_cast<LvglTheme*>(theme);
    
    // Get the active screen
    lv_obj_t* screen = lv_screen_active();

    // Set font
    auto text_font = lvgl_theme->text_font()->font();
    auto icon_font = lvgl_theme->icon_font()->font();
    auto large_icon_font = lvgl_theme->large_icon_font()->font();

    if (text_font->line_height >= 40) {
        lv_obj_set_style_text_font(mute_label_, large_icon_font, 0);
        lv_obj_set_style_text_font(battery_label_, large_icon_font, 0);
        lv_obj_set_style_text_font(network_label_, large_icon_font, 0);
    } else {
        lv_obj_set_style_text_font(mute_label_, icon_font, 0);
        lv_obj_set_style_text_font(battery_label_, icon_font, 0);
        lv_obj_set_style_text_font(network_label_, icon_font, 0);
    }

    // Set parent text color
    lv_obj_set_style_text_font(screen, text_font, 0);
    lv_obj_set_style_text_color(screen, lvgl_theme->text_color(), 0);

    // Set background image
    if (lvgl_theme->background_image() != nullptr) {
        lv_obj_set_style_bg_image_src(container_, lvgl_theme->background_image()->image_dsc(), 0);
    } else {
        lv_obj_set_style_bg_image_src(container_, nullptr, 0);
        lv_obj_set_style_bg_color(container_, lvgl_theme->background_color(), 0);
    }
    
    // Update status bar background color with 50% opacity
    lv_obj_set_style_bg_opa(status_bar_, LV_OPA_50, 0);
    lv_obj_set_style_bg_color(status_bar_, lvgl_theme->background_color(), 0);
    
    // Update status bar elements
    lv_obj_set_style_text_color(network_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_text_color(status_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_text_color(notification_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_text_color(mute_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_text_color(battery_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_text_color(emoji_label_, lvgl_theme->text_color(), 0);

    // Set content background opacity
    lv_obj_set_style_bg_opa(content_, LV_OPA_TRANSP, 0);

    // If we have the chat message style, update all message bubbles
#if CONFIG_USE_WECHAT_MESSAGE_STYLE
    // Iterate through all children of content (message containers or bubbles)
    uint32_t child_count = lv_obj_get_child_cnt(content_);
    for (uint32_t i = 0; i < child_count; i++) {
        lv_obj_t* obj = lv_obj_get_child(content_, i);
        if (obj == nullptr) continue;
        
        lv_obj_t* bubble = nullptr;
        
        // 检查这个对象是容器还是气泡
        // 如果是容器（用户或系统消息），则获取其子对象作为气泡
        // 如果是气泡（助手消息），则直接使用
        if (lv_obj_get_child_cnt(obj) > 0) {
            // 可能是容器，检查它是否为用户或系统消息容器
            // 用户和系统消息容器是透明的
            lv_opa_t bg_opa = lv_obj_get_style_bg_opa(obj, 0);
            if (bg_opa == LV_OPA_TRANSP) {
                // 这是用户或系统消息的容器
                bubble = lv_obj_get_child(obj, 0);
            } else {
                // 这可能是助手消息的气泡自身
                bubble = obj;
            }
        } else {
            // 没有子元素，可能是其他UI元素，跳过
            continue;
        }
        
        if (bubble == nullptr) continue;
        
        // 使用保存的用户数据来识别气泡类型
        void* bubble_type_ptr = lv_obj_get_user_data(bubble);
        if (bubble_type_ptr != nullptr) {
            const char* bubble_type = static_cast<const char*>(bubble_type_ptr);
            
            // 根据气泡类型应用正确的颜色
            if (strcmp(bubble_type, "user") == 0) {
                lv_obj_set_style_bg_color(bubble, lvgl_theme->user_bubble_color(), 0);
            } else if (strcmp(bubble_type, "assistant") == 0) {
                lv_obj_set_style_bg_color(bubble, lvgl_theme->assistant_bubble_color(), 0); 
            } else if (strcmp(bubble_type, "system") == 0) {
                lv_obj_set_style_bg_color(bubble, lvgl_theme->system_bubble_color(), 0);
            } else if (strcmp(bubble_type, "image") == 0) {
                lv_obj_set_style_bg_color(bubble, lvgl_theme->system_bubble_color(), 0);
            }
            
            // Update border color
            lv_obj_set_style_border_color(bubble, lvgl_theme->border_color(), 0);
            
            // Update text color for the message
            if (lv_obj_get_child_cnt(bubble) > 0) {
                lv_obj_t* text = lv_obj_get_child(bubble, 0);
                if (text != nullptr) {
                    // 根据气泡类型设置文本颜色
                    if (strcmp(bubble_type, "system") == 0) {
                        lv_obj_set_style_text_color(text, lvgl_theme->system_text_color(), 0);
                    } else {
                        lv_obj_set_style_text_color(text, lvgl_theme->text_color(), 0);
                    }
                }
            }
        } else {
            ESP_LOGW(TAG, "child[%lu] Bubble type is not found", i);
        }
    }
#else
    // Simple UI mode - just update the main chat message
    if (chat_message_label_ != nullptr) {
        lv_obj_set_style_text_color(chat_message_label_, lvgl_theme->text_color(), 0);
    }
    
    if (emoji_label_ != nullptr) {
        lv_obj_set_style_text_color(emoji_label_, lvgl_theme->text_color(), 0);
    }
#endif
    
    // Update low battery popup
    lv_obj_set_style_bg_color(low_battery_popup_, lvgl_theme->low_battery_color(), 0);

    // No errors occurred. Save theme to settings
    Display::SetTheme(lvgl_theme);
}
