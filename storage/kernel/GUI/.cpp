module;

#include <nlohmann/json.hpp>
#include "storage/folder_metadata.hpp"
#include <ctime>
#if defined(_WIN32)
#include "profile.hpp"
#endif

module storage.kernel.GUI;

import std;

import external.curl;
import external.Vulkan;
import external.GLFW;

import lgo.dev;
import lgo.io.file;
import lgo.math;
import lgo.GUI;

#if defined(_WIN32)
import storage.dialog;
#endif
import storage.http;
import storage.google;
import storage.kernel.load;
import storage.kernel.GUI.model;
import storage.encode;
import storage.local;

namespace
{
    class profile_image_t : public lgo::rect_t
    {
        lgo::engine_t* m_engine;
        lgo::pixmap_t m_pixels{128,32}; // 32 RGBA pixels per row.
        lgo::image_t m_image;
        lgo::image_view_t m_view;
        auto release() -> void { m_view = {}; m_image.clear(); }
        auto upload() -> void
        {
            auto guard{m_engine->gpu_lock()};
            auto commands{m_engine->command_buffer_create("profile.upload")};
            lgo::buffer_t staging{{.name="profile.staging",
                .device_physical=&m_engine->device_physical_get(),.device=&m_engine->device_get(),
                .pixmap=&m_pixels}};
            // Photos are encoded as sRGB. Decode on sampling only when the
            // framebuffer will encode linear output back to sRGB; UNORM
            // surface fallbacks instead preserve the original encoded bytes.
            const auto surface = m_engine->format_get();
            const auto format = surface==vk::Format::eB8G8R8A8Srgb || surface==vk::Format::eR8G8B8A8Srgb ?
                vk::Format::eR8G8B8A8Srgb : vk::Format::eR8G8B8A8Unorm;
            m_image.init({.name="profile",.device_physical=&m_engine->device_physical_get(),
                .device=&m_engine->device_get(),.command_buffer=&commands,.buffer=&staging,
                .width=32,.height=32,.format=format,
                .usage=vk::ImageUsageFlagBits::eTransferDst|vk::ImageUsageFlagBits::eSampled,
                .property=vk::MemoryPropertyFlagBits::eDeviceLocal});
            m_view.init({.name="profile",.device=&m_engine->device_get(),
                .image=&m_image.interface_get(),.format=format,
                .aspect=vk::ImageAspectFlagBits::eColor});
            commands.end();
            const vk::SubmitInfo info{.commandBufferCount=1,.pCommandBuffers=&*commands};
            m_engine->command_queue_get().submit(info,nullptr);
            m_engine->command_queue_get().waitIdle();
        }
        auto fallback() -> void
        {
            for (std::int64_t y{};y<32;++y) for (std::int64_t x{};x<32;++x)
            {
                const bool head = (x-16)*(x-16)+(y-11)*(y-11)<30;
                const bool body = y>19 && (x-16)*(x-16)+(y-31)*(y-31)<120;
                for (int c{};c<3;++c) m_pixels[x*4+c,y]=std::byte{static_cast<unsigned char>(head||body?210:65)};
                m_pixels[x*4+3,y]=std::byte{255};
            }
        }
        auto decode(const std::string& data) -> bool
        {
            if (data.empty() || data.size()>1024*1024) return false;
#if defined(_WIN32)
            const auto initialized = CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
            struct uninit_t { bool enabled; ~uninit_t(){if(enabled)CoUninitialize();} } uninit{SUCCEEDED(initialized)};
            IWICImagingFactory* factory_ptr{};
            if (FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,
                IID_IWICImagingFactory,reinterpret_cast<void**>(&factory_ptr)))) return false;
            std::unique_ptr<IWICImagingFactory,storage_com_release_t<IWICImagingFactory>> factory{factory_ptr};
            IWICStream* stream_ptr{};
            if (FAILED(factory->CreateStream(&stream_ptr))) return false;
            std::unique_ptr<IWICStream,storage_com_release_t<IWICStream>> stream{stream_ptr};
            if (FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(data.data())),
                static_cast<DWORD>(data.size())))) return false;
            IWICBitmapDecoder* decoder_ptr{};
            if (FAILED(factory->CreateDecoderFromStream(stream.get(),nullptr,WICDecodeMetadataCacheOnDemand,&decoder_ptr))) return false;
            std::unique_ptr<IWICBitmapDecoder,storage_com_release_t<IWICBitmapDecoder>> decoder{decoder_ptr};
            IWICBitmapFrameDecode* frame_ptr{};
            if (FAILED(decoder->GetFrame(0,&frame_ptr))) return false;
            std::unique_ptr<IWICBitmapFrameDecode,storage_com_release_t<IWICBitmapFrameDecode>> frame{frame_ptr};
            UINT width{},height{};
            if (FAILED(frame->GetSize(&width,&height)) || !width || !height || width>4096 || height>4096) return false;
            IWICBitmapScaler* scaler_ptr{};
            if (FAILED(factory->CreateBitmapScaler(&scaler_ptr))) return false;
            std::unique_ptr<IWICBitmapScaler,storage_com_release_t<IWICBitmapScaler>> scaler{scaler_ptr};
            if (FAILED(scaler->Initialize(frame.get(),32,32,WICBitmapInterpolationModeFant))) return false;
            IWICFormatConverter* converter_ptr{};
            if (FAILED(factory->CreateFormatConverter(&converter_ptr))) return false;
            std::unique_ptr<IWICFormatConverter,storage_com_release_t<IWICFormatConverter>> converter{converter_ptr};
            if (FAILED(converter->Initialize(scaler.get(),GUID_WICPixelFormat32bppRGBA,
                WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom))) return false;
            return SUCCEEDED(converter->CopyPixels(nullptr,128,4096,reinterpret_cast<BYTE*>(&m_pixels[0])));
#else
            // Photos belong to Google users, which only the Windows build can sign in.
            return false;
#endif
        }
      public:
        profile_image_t(lgo::engine_t* engine,lgo::depth_tracker_t* tracker,lgo::depth_range_t depth,
                        lgo::pos_2D pos,lgo::size_2D size)
            :lgo::rect_t{engine,tracker,depth,pos,size,&m_view},m_engine{engine}
        {
            fallback();
            if (engine->gpu_available())
                try { upload(); }
                catch (const vk::DeviceLostError&) { engine->device_lost(); }
            engine->texture_observer_set(this,[this]{release();},[this]{upload();});
        }
        ~profile_image_t() override
        {
            hide();
            m_engine->texture_observer_remove(this);
            auto guard{m_engine->gpu_lock()};
            try { m_engine->flush(); } catch (...) { }
            release();
        }
        auto picture(const std::string& data) -> void
        {
            // Hide the primitive before replacing the image it references.
            const bool visible = status()==shown;
            hide();
            auto guard{m_engine->gpu_lock()};
            m_engine->flush();
            if (!decode(data)) fallback();
            release();
            if (m_engine->gpu_available())
                try { upload(); }
                catch (const vk::DeviceLostError&) { m_engine->device_lost(); }
            if (visible) show();
        }
    };

    auto file_size_text(std::uint64_t size) -> std::string
    {
        constexpr std::array<std::string_view,4> units{"B","kB","MB","GB"};
        std::size_t unit{};
        // Integer division truncates fractions without floating-point rounding
        // or overflow, including UINT64_MAX. GB is the largest display unit.
        while (size>=1024 && unit+1<units.size())
        {
            size/=1024;
            ++unit;
        }
        return std::format("{} {}",size,units[unit]);
    }

    auto entry_time_text(const nlohmann::json& entry) -> std::string
    {
        if (!entry.contains("time")) return "—";
        const auto seconds = entry.at("time").get<std::int64_t>();
        const auto value = static_cast<std::time_t>(seconds);
        std::tm local{};
#if defined(_WIN32)
        if (localtime_s(&local,&value)) return "—";
#else
        if (!localtime_r(&value,&local)) return "—";
#endif
        char buffer[32]{};
        if (!std::strftime(buffer,sizeof(buffer),"%Y-%m-%d %H:%M:%S",&local)) return "—";
        return buffer;
    }

    auto clipboard_sequence() -> std::uint32_t
    {
#if defined(_WIN32)
        return GetClipboardSequenceNumber();
#else
        return 0;
#endif
    }

    enum class os_clipboard_status_t { ok_files, ok_no_files, busy_error };
    struct os_clipboard_result_t
    {
        os_clipboard_status_t status{os_clipboard_status_t::ok_no_files};
        std::vector<std::string> files;
    };

    auto clipboard_dropped_files() -> os_clipboard_result_t
    {
        os_clipboard_result_t out;
#if defined(_WIN32)
        bool opened{};
        for (int attempt = 0; attempt < 3; ++attempt)
        {
            if (OpenClipboard(nullptr))
            {
                opened = true;
                break;
            }
            if (attempt < 2)
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
        if (!opened)
        {
            out.status = os_clipboard_status_t::busy_error;
            return out;
        }
        struct closer_t { ~closer_t() { CloseClipboard(); } } closer;
        if (!IsClipboardFormatAvailable(CF_HDROP)) return out;
        const auto handle{ GetClipboardData(CF_HDROP) };
        if (!handle)
        {
            out.status = os_clipboard_status_t::busy_error;
            return out;
        }
        const auto hdrop{ reinterpret_cast<HDROP>(handle) };
        const UINT count{ DragQueryFileW(hdrop, 0xFFFFFFFFu, nullptr, 0) };
        if (count == 0)
        {
            out.status = os_clipboard_status_t::busy_error;
            return out;
        }
        for (UINT i{ 0 }; i < count; ++i)
        {
            const UINT len{ DragQueryFileW(hdrop, i, nullptr, 0) };
            if (len == 0)
            {
                out.status = os_clipboard_status_t::busy_error;
                out.files.clear();
                return out;
            }
            std::wstring buffer(len + 1, L'\0');
            if (DragQueryFileW(hdrop, i, buffer.data(), len + 1) != len)
            {
                out.status = os_clipboard_status_t::busy_error;
                out.files.clear();
                return out;
            }
            buffer.resize(len);
            out.files.push_back(lgo::path_utf8(std::filesystem::path(buffer)));
        }
        if (out.files.empty())
        {
            out.status = os_clipboard_status_t::busy_error;
            return out;
        }
        out.status = os_clipboard_status_t::ok_files;
#endif
        return out;
    }

    // Header and entries share the same column geometry. Reserve the actions
    // first so narrowing the filename clip can never move buttons off-screen.
    class directory_columns_t: public lgo::divx_soft_t
    {
        std::shared_ptr<lgo::GUI_object_t> m_name, m_size_label, m_time_label, m_actions;
        std::shared_ptr<lgo::std_liney_t> m_size_line, m_time_line, m_actions_line;
        // Compact (phone) layout: name and size on the first line; entries put
        // their actions on a second line, the header has no actions column.
        bool m_compact{}, m_two_lines{};

        auto layout() -> void
        {
            if (!m_name) return;
            constexpr std::int64_t name_min{120}, size_width{100}, time_width{190};
            const auto gap{2 * lgo::std_margin.x + lgo::std_line_size.x};
            const auto actions_width{6 * 32 + 5 * lgo::std_line_size.x + 10 * lgo::std_margin.x};
            const auto width{get_size().x}, height{get_size().y};
            if (m_compact)
            {
                const auto line{m_two_lines ? (height - lgo::std_margin.x) / 2 : height};
                const auto at{get_pos()};
                const auto name_width{std::max<std::int64_t>(0, width - size_width - gap)};
                m_name->set_size({name_width, line});
                m_name->set_pos(at);
                const auto size_x{at.x + name_width + gap};
                m_size_line->set_pos({size_x - lgo::std_margin.x - lgo::std_line_size.x, at.y});
                m_size_line->set_size({lgo::std_line_size.x, line});
                m_size_label->set_pos({size_x, at.y});
                m_size_label->set_size({size_width, line});
                m_time_line->set_size({0, line});
                m_time_label->set_size({0, line});
                m_actions_line->set_size({0, line});
                m_actions->set_pos({at.x, at.y + line + lgo::std_margin.x});
                m_actions->set_size(m_two_lines ? lgo::size_2D{actions_width, line} : lgo::size_2D{0, 0});
                return;
            }
            const bool show_size{width >= name_min + size_width + actions_width + 2 * gap};
            const bool show_time{width >= name_min + size_width + time_width + actions_width + 3 * gap};
            const auto name_width{std::max<std::int64_t>(0,
                width - actions_width - gap - (show_size ? size_width + gap : 0) - (show_time ? time_width + gap : 0))};
            const auto at{get_pos()};
            m_name->set_size({name_width, height});
            m_name->set_pos(at);
            const auto size_x{at.x + name_width + gap};
            // Hidden children still have layout margins in a div. Ghost children
            // and explicit positions remove the entire optional column and gap.
            m_size_line->set_pos({size_x - lgo::std_margin.x - lgo::std_line_size.x, at.y});
            m_size_line->set_size({show_size ? lgo::std_line_size.x : 0, height});
            m_size_label->set_pos({size_x, at.y});
            m_size_label->set_size({show_size ? size_width : 0, height});
            const auto time_x = size_x + (show_size ? size_width + gap : 0);
            m_time_line->set_pos({time_x-lgo::std_margin.x-lgo::std_line_size.x,at.y});
            m_time_line->set_size({show_time ? lgo::std_line_size.x : 0,height});
            m_time_label->set_pos({time_x,at.y});
            m_time_label->set_size({show_time ? time_width : 0,height});
            const auto actions_x{at.x + width - actions_width};
            m_actions_line->set_pos({actions_x - lgo::std_margin.x - lgo::std_line_size.x, at.y});
            m_actions_line->set_size({lgo::std_line_size.x, height});
            m_actions->set_pos({actions_x, at.y});
            m_actions->set_size({actions_width, height});
        }
      public:
        directory_columns_t(lgo::engine_t* engine, lgo::depth_tracker_t* tracker,
                            lgo::depth_range_t depth, lgo::pos_2D pos, lgo::size_2D size,
                            bool compact = false, bool two_lines = false)
            : lgo::divx_soft_t{engine, tracker, depth, pos, size, lgo::std_margin,
                {lgo::alignment_x::left, lgo::alignment_y::top}}, m_compact{compact}, m_two_lines{two_lines}
        {
            m_size_line = add_object_ghost_shared<lgo::std_liney_t>(
                depth, lgo::size_1D{size.y}, lgo::std_dark_gray);
            m_time_line = add_object_ghost_shared<lgo::std_liney_t>(
                depth, lgo::size_1D{size.y}, lgo::std_dark_gray);
            m_actions_line = add_object_ghost_shared<lgo::std_liney_t>(
                depth, lgo::size_1D{size.y}, lgo::std_dark_gray);
        }
        auto columns(std::shared_ptr<lgo::GUI_object_t> name,
                     std::shared_ptr<lgo::GUI_object_t> size,
                     std::shared_ptr<lgo::GUI_object_t> time,
                     std::shared_ptr<lgo::GUI_object_t> actions) -> void
        {
            m_name = std::move(name); m_size_label = std::move(size); m_time_label = std::move(time); m_actions = std::move(actions);
            layout();
        }
        auto set_size(lgo::size_2D size) -> void override
        {
            lgo::divx_soft_t::set_size(size);
            layout();
        }
    };
    constexpr std::size_t max_concurrent_preparations{ 8 };
    constexpr std::size_t max_visible_task_rows{ 40 };
    constexpr std::size_t max_finished_auto_keep{ 5 };

    auto active_preparation_count(const load_state_t& state) -> std::size_t
    {
        using namespace std::chrono_literals;
        std::size_t count{};
        auto count_list = [&](const auto& list)
        {
            for (const auto& task : list)
            {
                if (const auto upload{std::dynamic_pointer_cast<upload_task_t>(task)})
                {
                    if (upload->m_prepared.valid() && upload->m_prepared.wait_for(0s) != std::future_status::ready)
                        ++count;
                }
                else if (const auto download{std::dynamic_pointer_cast<download_task_t>(task)})
                {
                    if (download->m_prepared.valid() && download->m_prepared.wait_for(0s) != std::future_status::ready)
                        ++count;
                }
            }
        };
        count_list(state.m_task_list);
        count_list(state.m_finished_tasks);
        return count;
    }

    auto schedule_preparation(load_state_t& state, const std::shared_ptr<load_task_t>& task) -> bool
    {
        if (!task || !task->m_retry_prepare) return false;
        if (active_preparation_count(state) < max_concurrent_preparations)
        {
            task->m_prep_queued = false;
            task->m_retry_prepare();
            return true;
        }
        task->m_prep_queued = true;
        return false;
    }

    auto visible_task_row_count(const load_state_t& state) -> std::size_t
    {
        std::size_t count{};
        for (const auto& task : state.m_task_list)
            if (task->m_has_row && !task->m_row_removed) ++count;
        for (const auto& task : state.m_finished_tasks)
            if (task->m_has_row && !task->m_row_removed) ++count;
        return count;
    }

    auto task_row_attach(load_state_t* state, const std::shared_ptr<load_task_t>& task) -> void;
}

auto message_loop(lgo::engine_t* engine, GUI_persistent_t* persistent, curl_multi_worker_t* multi,
                  load_state_t* load_state, blob_queue_t* blob_queue) -> bool
{
    using namespace std::chrono_literals;
    // Do this before accepting pending dialog decisions or applying listings.
    // Poll even when every pool slot is busy or a delete has a network error.
    for (const auto& task : load_state->m_task_list)
        if (auto operation{std::dynamic_pointer_cast<directory_task_t>(task)})
            directory_notify_unlinked(*operation);
    const auto deferred_deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds{3};
    while (!persistent->m_deferred.empty() && std::chrono::steady_clock::now()<deferred_deadline)
    {
        auto action{std::move(persistent->m_deferred.front())};
        persistent->m_deferred.pop_front();
        action();
    }
    if (persistent->m_dialog)
    {
        persistent->m_dialog->resize(engine->get_window_size());
        if (const auto decision{persistent->m_dialog->decision()})
        {
            if (persistent->m_dialog_done(*decision, persistent->m_dialog->values()))
            {
                persistent->m_dialog_done = {};
                persistent->m_dialog.reset();
            }
        }
    }
    if (!persistent->m_dialog && !persistent->m_dialog_queue.empty())
    {
        auto show{std::move(persistent->m_dialog_queue.front())};
        persistent->m_dialog_queue.pop_front();
        show();
    }
    if (auto builder = persistent->m_listing_builder; builder && *builder)
        (*builder)();
    for (auto entry{persistent->m_listings.begin()}; entry != persistent->m_listings.end();)
    {
        if (entry->control->paused && entry->generation == persistent->m_listing_generation)
            persistent->m_directory_status->set_text("目錄更新失敗");
        if(entry->applied)
        {
            if(entry->generation==persistent->m_listing_generation && persistent->m_listing_builder)
            {++entry;continue;}
            entry=persistent->m_listings.erase(entry);continue;
        }
        if (entry->future.wait_for(0s) != std::future_status::ready)
        {
            ++entry;
            continue;
        }
        try
        {
            auto result = entry->future.get();
            if (entry->generation == persistent->m_listing_generation &&
                entry->session == load_state->m_session)
            {
                entry->apply(std::move(result));
                entry->applied=true;
                persistent->m_directory_status->set_text("");
            }
        }
        catch (const std::exception& error)
        {
            if (entry->generation == persistent->m_listing_generation)
            {
                persistent->m_directory_status->set_text("目錄更新失敗");
                lgo::log_file("Directory refresh failed (generation=" + std::to_string(entry->generation) + ")\n");
            }
        }
        if (entry->control->paused && entry->generation == persistent->m_listing_generation)
            persistent->m_directory_status->set_text("目錄更新失敗");
        if(entry->applied && persistent->m_listing_builder){++entry;continue;}
        entry = persistent->m_listings.erase(entry);
    }
    for (const auto& button : persistent->m_account_buttons)
        button->set_enabled(load_state->m_session && !persistent->m_switching,
            persistent->m_switching ? "設定套用中，請稍候" : "請先登入空間");
    if (persistent->m_login_button) persistent->m_login_button->set_enabled(!persistent->m_switching,"設定套用中，請稍候");
    if (persistent->m_paste_button)
        persistent->m_paste_button->set_enabled(
            load_state->m_session && !load_state->m_session->clearing && !persistent->m_switching &&
            !persistent->m_breadcrumb_folder.empty() && persistent->m_cached_session == load_state->m_session,
            persistent->m_switching ? "設定套用中，請稍候" : !load_state->m_session ? "請先登入空間" :
            load_state->m_session->clearing ? "正在清除空間" : "目前資料夾尚未載入完成");
    if (persistent->m_folder_update)
    {
        const bool ready = persistent->m_current_session==load_state->m_session && load_state->m_session &&
            !load_state->m_session->clearing && !persistent->m_switching && persistent->m_listings.empty();
        const auto reason = persistent->m_switching ? "設定套用中，請稍候" : !load_state->m_session ? "請先登入空間" :
            load_state->m_session->clearing ? "正在清除空間" : "目前資料夾尚未載入完成";
        persistent->m_folder_update->set_enabled(ready &&
            persistent->m_current_folder.at("version_min")!=storage_format::current_version,
            ready ? "目前資料夾及其子內容已是最新格式" : reason);
        persistent->m_folder_download->set_enabled(ready,reason);
        persistent->m_folder_copy->set_enabled(ready && persistent->m_breadcrumb_folder!=load_state->m_session->root,
            ready ? "根目錄無法複製：同一空間內沒有可貼上的目的地" : reason);
    }
    if (persistent->m_account_menu)
    {
        if (persistent->m_switching || persistent->m_dialog)
            persistent->m_close_accounts();
        else persistent->m_layout_accounts();
    }
    collect_finished_tasks(*load_state, *multi);
    if(load_state->m_restore_job.valid() && load_state->m_restore_job.wait_for(std::chrono::seconds{0})==std::future_status::ready)
    {
        try{for(auto& journal:load_state->m_restore_job.get())load_state->m_restore_queue.push_back(std::move(journal));}
        catch(const std::exception& error){persistent->m_directory_status->set_text("續傳紀錄載入失敗");lgo::log_file(std::string{"Recovery failed: "}+error.what()+"\n");}
    }
    // Construct at most one restored GUI row per frame; disk replay happened
    // on the loader worker, and its task preparation restores routes off-thread.
    if(!load_state->m_restore_queue.empty())
    {
        auto journal=std::move(load_state->m_restore_queue.front());load_state->m_restore_queue.pop_front();
        if(!load_state->m_known_journals.contains(journal->path()))
        {
            const auto intent=journal->intent();
            if(auto session=load_state->m_restore_session(intent))
                begin_task(load_state,std::move(session),intent.at("kind"),intent.at("path"),intent.at("pos"),journal);
        }
    }

    {
        std::size_t active_preps{ active_preparation_count(*load_state) };
        for (const auto& task : load_state->m_task_list)
        {
            if (active_preps >= max_concurrent_preparations) break;
            if (task->m_prep_queued && !task->m_control->cancelled &&
                !task->m_control->paused && !task->m_control->user_paused && task->m_retry_prepare)
            {
                if (schedule_preparation(*load_state, task))
                    ++active_preps;
            }
        }
        std::size_t terminal_cleanable{};
        for (const auto& task : load_state->m_finished_tasks)
            if (!task->m_dismissed &&
                (task->m_result == task_result_t::completed || task->m_result == task_result_t::cancelled))
                ++terminal_cleanable;
        for (auto& task : load_state->m_finished_tasks)
        {
            if (terminal_cleanable <= max_finished_auto_keep) break;
            if (!task->m_dismissed &&
                (task->m_result == task_result_t::completed || task->m_result == task_result_t::cancelled))
            {
                task->m_dismissed = true;
                --terminal_cleanable;
            }
        }
        if (load_state->m_progress_column)
        {
            const auto col_h{ std::max<std::int64_t>(0, load_state->m_progress_column->get_size().y) };
            const auto row_cap{ std::min(max_visible_task_rows,
                std::max<std::size_t>(1, static_cast<std::size_t>(col_h / 96))) };
            auto visible{ visible_task_row_count(*load_state) };
            for (const auto& task : load_state->m_task_list)
            {
                if (visible >= row_cap) break;
                if (!task->m_has_row && !task->m_row_removed && !task->m_dismissed)
                {
                    task_row_attach(load_state, task);
                    ++visible;
                }
            }
            for (const auto& task : load_state->m_finished_tasks)
            {
                if (visible >= row_cap) break;
                if (!task->m_has_row && !task->m_row_removed && !task->m_dismissed)
                {
                    task_row_attach(load_state, task);
                    ++visible;
                }
            }
        }
        if (persistent->m_queue_overflow_text)
        {
            std::size_t hidden_count{};
            for (const auto& task : load_state->m_task_list)
                if (!task->m_has_row && !task->m_row_removed && !task->m_dismissed) ++hidden_count;
            for (const auto& task : load_state->m_finished_tasks)
                if (!task->m_has_row && !task->m_row_removed && !task->m_dismissed) ++hidden_count;
            const auto overflow_text{ hidden_count ? "排隊中：還有 " + std::to_string(hidden_count) + " 項工作" : std::string{} };
            if (persistent->m_queue_overflow_text->get_text() != overflow_text)
                persistent->m_queue_overflow_text->set_text(overflow_text, false);
        }
    }
    for (auto entry{load_state->m_task_list.begin()}; entry != load_state->m_task_list.end();)
    {
        auto task{*entry++};
        task->m_control->retry_limit = load_state->m_settings.network_retries;
        if (task->m_session)
        {
            std::vector<std::shared_ptr<blob_queue_t>> gen_q, leg_q;
            task->m_session->snapshot_queues(gen_q, leg_q);
            for (const auto& queue : gen_q)
                queue->control()->retry_limit = load_state->m_settings.network_retries;
            for (const auto& queue : leg_q)
                queue->control()->retry_limit = load_state->m_settings.network_retries;
        }
        if (task->m_control->cancelled)
        {
            finish_task(*task, task_result_t::cancelled, "已取消：" + task->m_label);
            continue;
        }
        else if (task->m_control->paused)
        {
            if (load_state->m_upload_prefetch)
                load_state->m_upload_prefetch->cancel_owner(task->m_control);
            if (task->m_progress_text) task->m_progress_text->set_text(task_failure_text(*task), false);
        }
        else if (task->m_control->user_paused && task->m_progress_text)
        {
            if (task->m_progress_text)
                task->m_progress_text->set_text("已暫停：" + task->m_paused_text, false);
        }
        const bool directory{task->m_type == "directory"};
        const bool cancelled{task->m_control->cancelled};
        const bool failed{task->m_control->paused};
        const bool paused{task->m_control->user_paused};
        auto visible = [](const auto& button, bool show)
        {
            if (button)
            {
                if (show) button->show();
                else button->hide();
            }
        };
        visible(task->m_retry_button, !cancelled && failed);
        visible(task->m_pause_button, !directory && !cancelled && !failed && !paused);
        visible(task->m_resume_button, !directory && !cancelled && !failed && paused);
        visible(task->m_cancel_button, !directory && !cancelled && (failed || paused));
        const auto upload{std::dynamic_pointer_cast<upload_task_t>(task)};
        visible(task->m_skip_button, upload && !cancelled && failed && upload_can_skip(*upload));
        visible(task->m_action_separator, !directory && !cancelled && (failed || paused));
    }

    std::shared_ptr<blob_queue_t> held_primary;
    if (load_state->m_session)
    {
        held_primary = load_state->m_session->primary_queue();
        blob_queue = held_primary.get();
    }
    std::uint64_t queue_count{}, queue_cycles{};
    std::string queue_error,reserve_waits;
    auto inspect_queue=[&](const auto& queue)
    {
        queue->control()->retry_limit=load_state->m_settings.network_retries;
        queue_count+=queue->count();
        queue_cycles+=queue->cycle_rate();
        const auto wait=queue->control()->wait_status();
        if(!wait.empty())reserve_waits+=(reserve_waits.empty() ? "" : "；")+wait;
        try { queue->check_error(); }
        catch (const std::exception& error) { if (queue_error.empty()) queue_error=error.what(); }
    };
    if (load_state->m_session)
    {
        std::vector<std::shared_ptr<blob_queue_t>> gen_q, leg_q;
        load_state->m_session->snapshot_queues(gen_q, leg_q);
        for (const auto& queue : gen_q) inspect_queue(queue);
        for (const auto& queue : leg_q) inspect_queue(queue);
    }
    else if (blob_queue) inspect_queue(blob_queue);
    if(persistent->m_reserve_wait_text)
    {
        persistent->m_reserve_wait_text->set_text(reserve_waits.empty() ? "" : "預備 blob（"+reserve_waits+"）",false);
        if(reserve_waits.empty())persistent->m_reserve_wait_text->hide();
        else persistent->m_reserve_wait_text->show();
    }

    auto& easy_idle_arr{persistent->m_easy_idle};
    auto& load_easy_status_map{persistent->m_easy_status};
    const auto slot_limit = transfer_slots(load_state->m_session.get(), load_state->m_settings);
    persistent->m_worker_limit = slot_limit;
    load_state->m_request_slots.store(slot_limit, std::memory_order_relaxed);
    const auto parts = load_state->m_settings.batch_request ? load_state->m_settings.batch_size : 1;
    const auto max_window = std::numeric_limits<std::size_t>::max();
    // Directory operations keep every response of this window in memory, so it
    // follows the configured number and not the automatically raised one.
    const auto workers = load_state->m_settings.worker_count;
    load_state->m_directory_request_window.store(
        workers>max_window/parts ? max_window : workers*parts,std::memory_order_relaxed);
    // Retain idle handles when reducing the limit. In-flight handles and their
    // request mode are never reconstructed or cancelled by a settings change.
    for(std::size_t created=0;created<8 && load_easy_status_map.size()<slot_limit;++created)
    {
        easy_idle_arr.emplace_back();
        const auto index=load_easy_status_map.size();
        const auto key=easy_idle_arr.back().interface_get();
        load_easy_status_map[key].m_text_index=index;
        persistent->m_slot_keys.push_back(key);
    }

    persistent->m_blob_queue_cycle_rate->set_text("blob_queue_cycle_rate: " +
                                                  std::to_string(queue_cycles));
    persistent->m_blob_queue_count->set_text(queue_error.empty()
                                                 ? "blob_queue_count: " + std::to_string(queue_count)
                                                 : "預備佇列失敗：" + queue_error);
    const auto now_tp{std::chrono::steady_clock::now()};
    if (persistent->m_search_input)
    {
        const auto current_query{persistent->m_search_input->get_text()};
        if (current_query != persistent->m_search_pending_query)
        {
            persistent->m_search_pending_query = current_query;
            persistent->m_search_dirty = true;
            persistent->m_search_dirty_at = now_tp;
        }
        if (persistent->m_search_dirty && now_tp - persistent->m_search_dirty_at >= 120ms)
        {
            persistent->m_search_dirty = false;
            if (persistent->m_search_query != persistent->m_search_pending_query)
            {
                persistent->m_search_query = persistent->m_search_pending_query;
                persistent->m_selected_index.reset();
                if (persistent->m_rerender_directory) persistent->m_rerender_directory();
            }
        }
    }
    const bool diagnostics_key_down{glfwGetKey(engine->window_get(), GLFW_KEY_F3) == GLFW_PRESS};
    const bool telemetry_due{
        persistent->m_last_telemetry_update == std::chrono::steady_clock::time_point{} ||
        now_tp - persistent->m_last_telemetry_update >= 350ms};
    if (telemetry_due || diagnostics_key_down != persistent->m_diagnostics_visible)
    {
        persistent->show_diagnostics(diagnostics_key_down);
    }
    if (telemetry_due)
    {
        persistent->m_last_telemetry_update = now_tp;
        const auto active_workers{load_easy_status_map.size() - easy_idle_arr.size()};
        const auto t_in{collect_telemetry_input(*load_state, load_state->m_session.get(),
            active_workers, persistent->m_worker_limit, static_cast<std::size_t>(queue_count))};
        const auto sample{persistent->m_telemetry_sampler.sample(now_tp, t_in)};
        auto strip{format_telemetry_strip(sample)};
        if (persistent->m_directory_status)
        {
            const auto status_msg{persistent->m_directory_status->get_text()};
            if (!status_msg.empty())
                strip = "[狀態] " + status_msg + "  |  " + strip;
        }
        if (const auto network = network_state(); network.phone)
            strip += "  |  網路: 手機熱點（" + network.name + "）";
        else if (!network.avoided.empty())
            strip += "  |  網路: " + network.name + "（不走手機熱點）";
        if (persistent->m_telemetry_text && strip != persistent->m_last_telemetry_text)
        {
            persistent->m_last_telemetry_text = strip;
            persistent->m_telemetry_text->set_text(strip, false);
        }
        for (auto& load_easy_status : load_easy_status_map)
        {
            const auto index = load_easy_status.second.m_text_index;
            if (!persistent->m_diagnostics_visible ||
                index / persistent->m_diagnostics_page_size != persistent->m_diagnostics_page) continue;
            std::string status_str{};
            if (load_easy_status.second.m_add_time.time_since_epoch() ==
                std::chrono::steady_clock::duration::zero())
            {
                status_str = "idle";
            }
            else
            {
                status_str = std::format("{:.1f}s, {}B",
                    std::chrono::duration<double>{now_tp - load_easy_status.second.m_add_time}.count(),
                    multi->read_progress(load_easy_status.first));
            }
            persistent->m_load_easy_status[index % persistent->m_diagnostics_page_size]->set_text(
                std::format("#{:02} {:#018x}, {}", load_easy_status.second.m_text_index + 1,
                            reinterpret_cast<std::uint64_t>(load_easy_status.first), status_str), false);
        }
    }

    // Bound GUI work to a unified 2 ms complete-then-submit budget so finished
    // transfers free buffers and pooled slots before admitting new requests.
    const auto frame_budget_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{2};
    multi->run();
    for (std::size_t completed{}; completed < 256 && std::chrono::steady_clock::now() < frame_budget_deadline; ++completed)
    {
        if (!multi->ready_nonempty())
        {
            break;
        }
        std::unique_ptr<curl_easy_t> easy{multi->ready_get_unique()};
        transfer_end(load_state, easy);
        load_easy_status_map[easy->interface_get()].m_add_time = {};
        easy_idle_arr.push_back(std::move(dynamic_cast<google_easy_t&>(*easy.get())));
    }
    load_pipeline_poll(load_state);
    for (std::size_t submitted{}; submitted < 256 && !easy_idle_arr.empty() &&
         load_easy_status_map.size() - easy_idle_arr.size() < slot_limit &&
         std::chrono::steady_clock::now() < frame_budget_deadline; ++submitted)
    {
        CURL* key{easy_idle_arr.back().interface_get()};
        if (transfer_begin(load_state, *multi, std::move(easy_idle_arr.back()), blob_queue))
        {
            load_easy_status_map[key].m_add_time = std::chrono::steady_clock::now();
            easy_idle_arr.pop_back();
        }
        else break;
    }
    // This loop hands over all transfers, so it must not sleep long while there are any.
    const bool busy{load_easy_status_map.size() > easy_idle_arr.size() ||
        std::ranges::any_of(load_state->m_task_list, [](const auto& task)
            { return !task->m_control->paused && !task->m_control->user_paused; })};
    engine->idle_wait_set(!busy ? 50ms : multi->ready_nonempty() ? 0ms : 5ms);
    for(const auto& task:load_state->m_task_list)
    {
        if(!task->m_progress_text || task->m_finishing || task->m_control->paused ||
            task->m_control->user_paused || task->m_control->cancelled)continue;
        const auto current=task->m_progress_text->get_text();
        if(task->m_wait_display.empty() || current!=task->m_wait_display)task->m_before_wait_text=current;
        auto wait=task->m_control->wait_status();
        // A shared reserve can block upload allocation without owning its task's requests.
        if(task->m_session && task->m_type=="upload")
            for(const auto& [address,queue]:task->m_session->queues)
            {
                const auto reserve_wait=queue->control()->wait_status();
                if(!reserve_wait.empty())wait+=(wait.empty() ? "" : "；")+std::string{"預備 blob "+address+" "+reserve_wait};
            }
        if(wait.empty())
        {
            if(current==task->m_wait_display)task->m_progress_text->set_text(task->m_before_wait_text,false);
            task->m_wait_display.clear();
        }
        else
        {
            task->m_wait_display=task->m_before_wait_text+"（"+wait+"）";
            task->m_progress_text->set_text(task->m_wait_display,false);
        }
    }
    return engine->message_loop();
}

#if defined(_WIN32)
// Android: android.cpp.
auto dialog_file(bool folder) -> std::vector<std::string>
{
    // IFileDialog::Show is modal: the constructor returns after selection or cancellation.
    // Waiting for ok() after cancellation would loop forever and ignore window-close requests.
    dialog_t dialog{folder};
    return dialog.result();
}
#endif

auto folder_create_callback(lgo::engine_t* engine, GUI_persistent_t* persistent,
                            load_state_t* state, std::string* pos) -> void
{
    const auto session{state->m_session};
    if (!session) return;
    const auto source{*pos};
    persistent->m_dialog_queue.push_back([=]
    {
        persistent->m_dialog = std::make_unique<lgo::modal_dialog_t>(
            engine, state->m_progress_column->get_depth_tracker(), "新增資料夾",
            std::vector<std::string>{},
            std::vector<std::pair<std::string, std::string>>{{"資料夾名稱", ""}});
        persistent->m_dialog_done = [=](bool accepted, const std::vector<std::string>& values)
        {
            if (!accepted) return true;
            try
            {
                directory_validate_name(values.at(0));
                if (state->m_session != session || session->clearing)
                    throw std::runtime_error{"空間已變更，請重新開啟對話框"};
                begin_directory_task(state, session, "directory-create", source, {}, {}, values[0]);
                return true;
            }
            catch (const std::exception& error) { persistent->m_dialog->error(error.what()); return false; }
        };
    });
}

namespace
{
    auto task_row_attach(load_state_t* state, const std::shared_ptr<load_task_t>& task) -> void
    {
        if (!state || !state->m_progress_column || task->m_has_row || task->m_row_removed) return;
        std::string text{ task->m_paused_text };
        double fraction{};
        if (task->m_result == task_result_t::completed)
        {
            text = "已完成：" + task->m_label;
            fraction = 1.;
        }
        else if (task->m_result == task_result_t::cancelled)
            text = "已取消：" + task->m_label;
        else if (task->m_result == task_result_t::cancelling)
            text = "取消中：" + task->m_label;
        else if (task->m_result == task_result_t::failed)
            text = "失敗：" + task->m_label;
        else if (task->m_control->paused)
        {
            text = task_failure_text(*task);
        }
        else if (task->m_control->user_paused)
            text = "已暫停：" + task->m_paused_text;
        else if (const auto upload{std::dynamic_pointer_cast<upload_task_t>(task)})
        {
            if (!upload->m_prep_queued && !upload->m_prepared.valid())
            {
                const auto done{ std::max(upload->m_saved_progress, upload->m_progress) };
                text = std::format("上傳：{}B/{}B {}", done, upload->m_size, upload->m_name);
                fraction = upload->m_size ? double(done) / upload->m_size : 0.;
            }
        }
        else if (const auto download{std::dynamic_pointer_cast<download_task_t>(task)})
        {
            if (!download->m_prep_queued && !download->m_prepared.valid())
            {
                const auto done{ std::max(download->m_saved_progress, download->m_progress) };
                text = std::format("下載：{}B/{}B {}", done, download->m_size, download->m_name);
                fraction = download->m_size ? double(done) / download->m_size : 0.;
            }
        }

        task->m_has_row = true;
        task->m_progress_div = state->m_progress_column->add_object<lgo::divy_flex_soft_t>(
            storage_content_depth, state->m_progress_column->space_x(lgo::std_margin), lgo::std_margin,
            lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top});
        auto row{state->m_progress_column->get_object_shared<lgo::divy_flex_soft_t>(task->m_progress_div)};
        task->m_progress_text = row->add_object_shared<lgo::text_line_scroll_std_t>(
            storage_content_depth, text, lgo::std_green_light, lgo::size_1D{256}, false);
        task->m_progress_bar = row->add_object_shared<lgo::progress_bar_t>(
            storage_content_depth, lgo::size_2D{256, 10}, lgo::std_green);
        if (fraction > 0.) task->m_progress_bar->set_fraction(fraction);
        const std::weak_ptr<load_task_t> weak{task};
        // All three primary actions occupy the same slot. Ghost children do
        // not reserve extra width when hidden; the cancel slot stays fixed.
        auto actions{row->add_object_shared<lgo::divx_soft_t>(
            storage_content_depth, lgo::div_create_from_member{}, lgo::size_1D{lgo::font_preference_t::default_get()[0]->leading_get()}, lgo::std_margin,
            row->space_x(lgo::std_margin),
            lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top})};
        task->m_pause_button = actions->add_object_ghost_shared<progress_button_t>(
            storage_content_depth, [weak]
            {
                if (auto task{weak.lock()})
                    task->pause(true);
            }, "暫停", lgo::std_white, lgo::size_1D{32});
        task->m_resume_button = actions->add_object_ghost_shared<progress_button_t>(
            storage_content_depth, [weak]
            {
                if (auto task{weak.lock()})
                    task->pause(false);
            }, "繼續", lgo::std_white, lgo::size_1D{32});
        task->m_resume_button->hide();
        task->m_retry_button = actions->add_object_shared<progress_button_t>(
            storage_content_depth,
            [weak]
            {
                if (auto task{weak.lock()})
                    retry_task(task);
            },
            "重試", lgo::std_white, lgo::size_1D{32});
        task->m_retry_button->hide();
        task->m_action_separator = actions->add_object_shared<lgo::std_liney_t>(
            storage_content_depth, lgo::size_1D{lgo::font_preference_t::default_get()[0]->leading_get()}, lgo::std_white);
        task->m_action_separator->hide();
        task->m_cancel_button = actions->add_object_shared<progress_button_t>(
            storage_content_depth,
            [weak]
            {
                if (auto task{weak.lock()})
                    task->m_control->cancel();
            },
            "取消", lgo::std_white, lgo::size_1D{32});
        task->m_cancel_button->set_tooltip("取消此傳輸；已下載的部分檔案可能保留在本機。");
        task->m_cancel_button->hide();
        task->m_skip_button = actions->add_object_shared<progress_button_t>(
            storage_content_depth,
            [weak]
            {
                if (auto task{std::dynamic_pointer_cast<upload_task_t>(weak.lock())})
                    skip_problems(task);
            },
            "略過", lgo::std_white, lgo::size_1D{32});
        task->m_skip_button->hide();
        task->m_confirm_button = actions->add_object_ghost_shared<progress_button_t>(
            storage_content_depth, [weak]
            {
                // Defer removal until input dispatch returns; destroying the
                // clicked control inside its own callback is unsafe.
                if (auto task{weak.lock()}) task->m_dismissed = true;
            }, "確定", lgo::std_white, lgo::size_1D{32});
        task->m_confirm_button->set_tooltip("移除此已結束工作的結果列。");
        task->m_confirm_button->hide();
        // A div applies leading margins differently to its first ghost child.
        // Anchor all primary actions explicitly to the reserved retry slot.
        task->m_pause_button->set_pos(task->m_retry_button->get_pos());
        task->m_resume_button->set_pos(task->m_retry_button->get_pos());
        task->m_confirm_button->set_pos(task->m_retry_button->get_pos());
        if (task->m_result != task_result_t::active)
        {
            task->m_pause_button->hide();
            if (task->m_result != task_result_t::cancelling)
                task->m_confirm_button->show();
        }
        else if (task->m_type == "directory")
        {
            task->m_pause_button->hide();
        }
    }

    auto task_row(load_state_t* state, const std::shared_ptr<load_task_t>& task,
                  std::string label, bool preparing = false) -> void
    {
        task->m_state = state;
        // Results and network failures identify the operation, independently
        // of transient preparation, resume and pause messages shown in the row.
        task->m_label = label;
        auto text{preparing ? "準備" + label : std::move(label)};
        if (task->m_journal)
        {
            state->m_known_journals.insert(task->m_journal->path());
            const auto saved=task->m_journal->progress("task");
            task->m_saved_progress=saved ? saved->value("progress",std::uint64_t{}) : 0;
            task->m_control->user_paused=task->m_journal->field("user_paused").value_or(false).get<bool>();
            if (task->m_saved_progress)
                text = "續傳：" + std::to_string(task->m_saved_progress) + "B " + text;
            if (task->m_control->user_paused)
                text = task->m_journal->field("paused_text").value_or(text).get<std::string>();
        }
        task->m_paused_text = text;
        task->m_control->retry_limit = state->m_settings.network_retries;
        task->m_self_i = state->m_task_list.emplace(state->m_task_list.end(), task);
        if (state->m_progress_column && visible_task_row_count(*state) < max_visible_task_rows)
            task_row_attach(state, task);
    }
} // namespace

auto begin_directory_task(load_state_t* state, std::shared_ptr<storage_session_t> session,
                          std::string kind, std::string source, nlohmann::json entity,
                          std::string destination, std::string name,
                          std::shared_ptr<task_journal_t> journal) -> void
{
    if (!session || session->clearing) return;
    if (!journal)
        journal = task_journal_t::create(nlohmann::json{{"kind", kind}, {"path", name}, {"pos", source},
            {"entity", entity}, {"destination", destination}, {"account_path", session->account_path},
            {"account_email", session->address}, {"account_namespace", session->storage_id}, {"root_directory", lgo::path_generic_utf8(lgo::utf8_path(session->root_path).parent_path())}, {"root", session->root}, {"routing",session->routing()}});
    session->restore_routing(journal->data().at("routing"));
    auto task{std::make_shared<directory_task_t>()};
    task->m_session = session; task->m_journal = journal; task->m_type = "directory";
    task->m_kind = kind; task->m_name = name; task->m_source = source;
    task->m_destination = destination; task->m_entity = std::move(entity);
    task_row(state, task, (kind == "directory-create" ? "新增資料夾：" :
        kind == "directory-move" ? "剪下貼上：" : kind == "directory-copy" ? "複製：" :
        kind == "directory-rename" ? "改名：" : kind == "directory-upgrade" ? "更新格式：" : "刪除：") + name);
    if (task->m_pause_button) task->m_pause_button->hide();
    // Share the publication chain: every read/modify/write of a directory is
    // ordered with existing uploads. A worker never reads GUI-owned containers.
    task->m_operation = std::async(std::launch::async,
        [task = task.get(), previous = state->m_upload_linked]
        {
            using namespace std::chrono_literals;
            while (previous.valid() && previous.wait_for(20ms) != std::future_status::ready)
                if (task->m_control->cancelled) throw std::runtime_error{"操作已中止"};
            if (task->m_control->cancelled) throw std::runtime_error{"操作已中止"};
            if(const auto routes=task->m_journal->field("routing"))task->m_session->restore_routing(*routes);
            directory_execute(*task);
        }).share();
    state->m_upload_linked = task->m_operation;
}

namespace
{
    // A task only has to find its place in the space again. Saving everything the
    // session knows would copy the index of all browsed folders into every task.
    auto task_routing(const storage_session_t& session, const std::string& pos, bool folder) -> nlohmann::json
    {
        auto owners = nlohmann::json::object(), kinds = nlohmann::json::object();
        for (const auto& id : {session.root, pos})
            if (const auto owner = session.find_owner(id))
            {
                owners[id] = *owner;
                kinds[id] = folder || id == session.root ? "folder" : "file";
            }
        return {{"owners", std::move(owners)}, {"kinds", std::move(kinds)}};
    }
    // Written into new uploads. Tasks without it may contain the reservations of the
    // scheduler that preceded the upload engine.
    constexpr int upload_engine_version{2};
    // The same for downloads: without it, a started task belongs to the old scheduler.
    constexpr int download_engine_version{1};
}

static auto restore_upload_format(upload_task_t& task) -> void
{
    if (!task.m_journal) return;
    const auto intent = task.m_journal->intent();
    const bool merged = intent.contains("content_encoding");
    const bool performance = task.m_journal->field("write_mode").has_value() ||
        task.m_journal->field("content_zstd").has_value();
    task.m_versioned_metadata = merged || intent.contains("blob_version") || !performance;
    task.m_blob_version = storage_format::version(
        nlohmann::json{{"version", intent.value("blob_version", std::uint64_t{})}});
    task.m_legacy_content = !merged && !performance;
    task.m_bytes_per_content = task.m_legacy_content && task.m_blob_version
        ? storage_format::content_capacity : storage_format::legacy_content_capacity;
    task.m_time = intent.value("time", std::int64_t{});
}

auto begin_upload_batch(load_state_t* state, std::shared_ptr<storage_session_t> session,
                        std::vector<std::string> paths, std::string pos,
                        std::shared_ptr<task_journal_t> journal) -> void
{
    std::vector<std::string> unique_paths;
    if (journal)
    {
        std::set<std::string> seen;
        unique_paths.reserve(paths.size());
        for (auto& path : paths)
            if (!path.empty() && seen.insert(path).second)
                unique_paths.push_back(std::move(path));
    }
    else
    {
#if defined(__ANDROID__)
        for (auto& path : paths)
            if (storage_local::exists(path)) unique_paths.push_back(std::move(path));
#else
        unique_paths = plan_upload_drop(paths).accepted_paths;
#endif
    }
    if (unique_paths.empty()) return;
    if (unique_paths.size() == 1)
    {
#if defined(__ANDROID__)
        const bool is_dir = storage_local::kind(unique_paths.front()) == storage_local::kind_t::directory;
#else
        std::error_code ec;
        const bool is_dir{ std::filesystem::is_directory(lgo::utf8_path(unique_paths.front()), ec) };
#endif
        begin_task(state, std::move(session), is_dir ? "upload-folder" : "upload-file",
                   std::move(unique_paths.front()), std::move(pos), std::move(journal));
        return;
    }
    if (session && session->clearing) return;
    const auto display_name = std::format("{} 個項目（{}）",
        unique_paths.size(), storage_local::name(unique_paths.front()));
    if (!journal && session)
        journal = task_journal_t::create(nlohmann::json{{"kind", "upload-files"},
                                                        {"path", display_name},
                                                        {"paths", unique_paths},
                                                        {"pos", pos},
                                                        {"account_path", session->account_path},
                                                        {"account_email", session->address},
                                                        {"account_namespace", session->storage_id},
                                                        {"root_directory", lgo::path_generic_utf8(lgo::utf8_path(session->root_path).parent_path())},
                                                        {"root", session->root},
                                                        {"routing", task_routing(*session, pos, true)},
                                                        {"write_mode", "generated_post"},
                                                        {"upload_engine", upload_engine_version},
                                                        {"blob_version", storage_format::current_version},
                                                        {"content_encoding", "62"}, {"time", storage_format::now()},
                                                        {"content_zstd", state->m_settings.content_zstd && content_zstd_available()}});
    if (session && journal)
    {
        if (const auto routing = journal->field("routing"))
            session->restore_routing(*routing);
    }
    auto task{std::make_shared<upload_task_t>()};
    task->m_session = session;
    task->m_journal = journal;
    restore_upload_format(*task);
    const auto saved_write_mode = journal ? journal->field("write_mode") : std::nullopt;
    task->m_write_mode = journal
        ? ((saved_write_mode && saved_write_mode->is_string() && saved_write_mode->get<std::string>() == "generated_post")
               ? upload_write_mode_t::generated_post
               : upload_write_mode_t::legacy_patch)
        : upload_write_mode_t::generated_post;
    const auto saved_zstd = journal ? journal->field("content_zstd") : std::nullopt;
    task->m_content_zstd = (saved_zstd && saved_zstd->is_boolean())
        ? saved_zstd->get<bool>()
        : (!journal && state->m_settings.content_zstd && content_zstd_available());
    if (task->m_content_zstd && !content_zstd_available())
        throw std::runtime_error{"續傳此任務需要支援 zstd 的建置"};
    task->m_type = "upload";
    task->m_is_batch = true;
    task->m_batch_paths = std::move(unique_paths);
    task->m_name = display_name;
    task->m_pos.m_main_id = pos;
    task_row(state, task, "上傳：" + display_name, true);
    task->m_retry_prepare = [task = task.get(), session]
    {
        auto held_queue{session ? session->primary_queue() : nullptr};
        task->wait_allocations();
        task->reset_scheduler_state();
        task->m_entity_arr.clear();
        task->m_problems.clear();
        task->m_top_level_indices.clear();
        task->m_size = 0;
        task->m_progress = 0;
        task->m_prepared =
            std::async(std::launch::async,
                       [task, held_queue = std::move(held_queue)]
                       {
                           auto* queue{held_queue.get()};
                           if (!queue)
                               throw std::runtime_error{"No account reserve is available."};
                           std::vector<std::filesystem::path> roots;
                           roots.reserve(task->m_batch_paths.size());
                           for (const auto& path : task->m_batch_paths) roots.push_back(lgo::utf8_path(path));
                           task->m_top_level_indices = upload_prepare(queue, task, roots, &task->m_pos);
                           upload_progress_ready(*task);
                       });
    };
    schedule_preparation(*state, task);
}

auto retry_task(const std::shared_ptr<load_task_t>& task) -> void
{
    if (const auto download{std::dynamic_pointer_cast<download_task_t>(task)})
        download_retry_files(*download);
    task->m_error.clear();
    task->pause(false);
    if (task->m_session)
    {
        std::vector<std::shared_ptr<blob_queue_t>> gen_q, leg_q;
        task->m_session->snapshot_queues(gen_q, leg_q);
        for (const auto& queue : gen_q) queue->retry();
        for (const auto& queue : leg_q) queue->retry();
    }
    task->m_control->retry();
    if (task->m_preparation_failed && task->m_retry_prepare)
    {
        task->m_preparation_failed = false;
        if (task->m_state) schedule_preparation(*task->m_state, task);
        else task->m_retry_prepare();
    }
}

auto skip_problems(const std::shared_ptr<upload_task_t>& task) -> void
{
    for (const auto& problem : task->m_problems) task->m_skip.insert(problem.path);
    retry_task(task);
}

auto begin_task(load_state_t* state, std::shared_ptr<storage_session_t> session, std::string kind,
                std::string path, std::string pos, std::shared_ptr<task_journal_t> journal) -> void
{
    if (kind == "upload-files")
    {
        if (!journal) throw std::invalid_argument{"Batch upload restoration requires a saved intent."};
        auto paths = journal->data().at("paths").get<std::vector<std::string>>();
        begin_upload_batch(state, std::move(session), std::move(paths), std::move(pos), std::move(journal));
        return;
    }
    if (kind.starts_with("directory-"))
    {
        if (!journal) throw std::invalid_argument{"Directory restoration requires a saved intent."};
        const auto saved = journal->intent();
        begin_directory_task(state, session, kind, pos, saved.at("entity"), saved.at("destination"), path, journal);
        return;
    }
    const bool upload{kind.starts_with("upload")};
    const bool folder{kind.ends_with("folder")};
    if (session && session->clearing)
        return;
    if (!journal && session)
    {
        nlohmann::json intent{{"kind", kind},
                              {"path", path},
                              {"pos", pos},
                              {"account_path", session->account_path},
                              {"account_email", session->address}, {"account_namespace", session->storage_id},
                              {"root_directory", lgo::path_generic_utf8(lgo::utf8_path(session->root_path).parent_path())},
                              {"root", session->root},
                              {"routing", task_routing(*session, pos, upload || folder)},
                              {"write_mode", "generated_post"},
                              {"content_zstd",state->m_settings.content_zstd && content_zstd_available()}};
        if (upload)
        {
            intent["upload_engine"] = upload_engine_version;
            intent["blob_version"] = storage_format::current_version;
            intent["content_encoding"] = "62";
            intent["time"] = storage_format::now();
        }
        else intent["download_engine"] = download_engine_version;
        journal = task_journal_t::create(std::move(intent));
    }
    if (session && journal)
    {
        if (const auto routing = journal->field("routing"))
            session->restore_routing(*routing);
    }
    if (upload)
    {
        auto task{std::make_shared<upload_task_t>()};
        task->m_session = session;
        task->m_journal = journal;
        restore_upload_format(*task);
    const auto saved_write_mode = journal ? journal->field("write_mode") : std::nullopt;
        task->m_write_mode = journal
            ? ((saved_write_mode && saved_write_mode->is_string() && saved_write_mode->get<std::string>() == "generated_post")
                   ? upload_write_mode_t::generated_post
                   : upload_write_mode_t::legacy_patch)
            : upload_write_mode_t::generated_post;
        const auto saved_zstd = journal ? journal->field("content_zstd") : std::nullopt;
        task->m_content_zstd = (saved_zstd && saved_zstd->is_boolean())
            ? saved_zstd->get<bool>()
            : (!journal && state->m_settings.content_zstd && content_zstd_available());
        if (task->m_content_zstd && !content_zstd_available())
            throw std::runtime_error{"續傳此任務需要支援 zstd 的建置"};
        task->m_type = "upload";
        task->m_name = path;
        task->m_pos.m_main_id = pos;
        task_row(state, task, "上傳：" + storage_local::display(path), true);
        task->m_retry_prepare = [task = task.get(), session, folder, path]
        {
            auto held_queue{session ? session->primary_queue() : nullptr};
            task->wait_allocations();
            task->reset_scheduler_state();
            task->m_entity_arr.clear();
            task->m_problems.clear();
            task->m_size = 0;
            task->m_progress = 0;
            task->m_prepared =
                std::async(std::launch::async,
                           [task, held_queue = std::move(held_queue), folder, path]
                           {
                               auto* queue{held_queue.get()};
                               if (!queue)
                                   throw std::runtime_error{"No account reserve is available."};
                               if (folder)
                                   folder_upload(queue, task, lgo::utf8_path(path), &task->m_pos);
                               else
                                   file_upload(queue, task, lgo::utf8_path(path), &task->m_pos);
                               upload_progress_ready(*task);
                           });
        };
        schedule_preparation(*state, task);
    }
    else
    {
        auto task{std::make_shared<download_task_t>()};
        task->m_session = session;
        task->m_journal = journal;
        task->m_dest_registry = state->m_dest_registry;
        task->m_type = "download";
        task->m_name = path;
        task->m_pos = pos;
        task->m_folder = folder;
#if defined(_WIN32)
        task->m_engine = session && journal && (journal->field("download_engine") ||
            !journal->field("destination_ready").value_or(false).get<bool>());
#endif
        task_row(state, task, "下載：" + storage_local::display(path), true);
        if (const auto locked_key = acquire_download_destination(*state, path, task); locked_key)
        {
            task->m_dest_lock_key = *locked_key;
        }
        else
        {
            task->m_error = "目的地正被另一個下載任務使用中";
            finish_task(*task, task_result_t::failed, "下載失敗：目的地正被另一個下載任務使用中");
            return;
        }
        auto launch = [state, task, folder, path, pos](bool accepted)
        {
            if (task->m_control->cancelled) return;
            if (!accepted)
            {
                task->m_error = "使用者未同意刪除已有的目的地";
                finish_task(*task, task_result_t::failed,
                            "下載失敗：" + storage_local::display(path) + "（" + task->m_error + "）");
                return;
            }
            task->m_retry_prepare = [task = task.get(), folder, path, pos]
            {
                task->m_error.clear();
                task->m_file_arr.clear();
                task->m_directories.clear();
                task->m_size = 0;
                task->m_progress = 0;
                task->m_prepared = std::async(std::launch::async,
                                              [task, folder, path, pos]
                                              {
                                                  if(task->m_journal && task->m_session)
                                                      if(const auto routes=task->m_journal->field("routing"))task->m_session->restore_routing(*routes);
                                                  google_easy_t request;
                                                  if (task->m_session)
                                                      request.m_account_context = task->m_session->account;
                                                  request.control_set(task->m_control);
                                                  request.m_journal = task->m_journal;
                                                  // Only the GUI confirmation path removes an existing
                                                  // destination. Restored jobs retain their durable output
                                                  // prefixes.
                                                  const auto saved = task->m_journal
                                                                         ? task->m_journal->data()
                                                                         : nlohmann::json::object();
                                                  if (!saved.value("destination_ready", false))
                                                  {
                                                      if (task->m_engine)
                                                          task->m_journal->set("download_engine", download_engine_version);
                storage_local::remove_all(path);
                                                      if (task->m_journal)
                                                          task->m_journal->set("destination_ready", true);
                                                  }
                                                  if (task->m_engine) return;
                                                  if (!download_manifest_restore(request,*task))
                                                  {
                                                      if (folder) folder_download(&request, task, pos, lgo::utf8_path(path));
                                                      else file_download(&request, task, pos, lgo::utf8_path(path));
                                                      download_manifest_save(*task);
                                                  }
                                              });
            };
            schedule_preparation(*state, task);
        };
        const auto saved = journal ? journal->intent() : nlohmann::json::object();
        if (saved.value("declined", false))
            launch(false);
        else if (!saved.value("destination_ready", false) &&
                 storage_local::exists(path))
        {
            if (state->m_confirm)
                state->m_confirm("目的地已存在，是否刪除後下載？\n" + storage_local::display(path), std::move(launch));
            else
                launch(false); // No GUI host is never implicit permission to delete.
        }
        else
            launch(true);
    }
}

auto restore_tasks(load_state_t* state,
                   const std::function<std::shared_ptr<storage_session_t>(const nlohmann::json&)>& session)
    -> void
{
    if (!storage_is_gui_thread())
    {
        for (auto& journal : task_journal_t::restore(nullptr, state->m_known_journals))
        {
            const auto intent = journal->intent();
            if (auto restored = session(intent))
                begin_task(state, std::move(restored), intent.at("kind"), intent.at("path"), intent.at("pos"), journal);
        }
        return;
    }
    if(state->m_restore_job.valid() || !state->m_restore_queue.empty())return;
    state->m_restore_session=session;
    state->m_restore_cancel->store(false);
    state->m_restore_job=std::async(std::launch::async,[cancel=state->m_restore_cancel, known=state->m_known_journals]{return task_journal_t::restore(cancel.get(), known);});
}

auto file_upload_callback(load_state_t* state, blob_queue_t*, std::string pos) -> void
{
    if (!state->m_session) return;
    auto files{ dialog_file(false) };
    if (files.empty()) return;
    begin_upload_batch(state, state->m_session, std::move(files), std::move(pos));
}
auto folder_upload_callback(load_state_t* state, blob_queue_t*, std::string pos) -> void
{
    if (!state->m_session) return;
    for (auto& folder : dialog_file(true))
        begin_task(state, state->m_session, "upload-folder", folder, pos);
}
auto file_download_callback(load_state_t* state, std::string name, std::string pos) -> void
{
    const auto paths{dialog_file(true)};
    if (paths.size() == 1)
        begin_task(state, state->m_session, "download-file",
        storage_local::child(paths.front(), name), pos);
}
auto folder_download_callback(load_state_t* state, std::string name, std::string pos) -> void
{
    const auto paths{dialog_file(true)};
    if (paths.size() == 1)
        begin_task(state, state->m_session, "download-folder",
        storage_local::child(paths.front(), name), pos);
}
auto delete_all_callback(std::shared_ptr<lgo::divy_hard_t>, std::shared_ptr<lgo::divy_soft_t>,
                         load_state_t* state) -> void
{
    if (state->m_clear_page)
        state->m_clear_page();
}
auto delete_all_confirm_callback(std::shared_ptr<lgo::divy_hard_t>, std::shared_ptr<lgo::divy_soft_t>,
                                 std::shared_ptr<lgo::text_line_flex_std_input_t>, load_state_t*) -> void
{
}
auto delete_all_cancel_callback(std::shared_ptr<lgo::divy_hard_t>) -> void {}

auto folder_button_callback(lgo::engine_t* engine, GUI_persistent_t* persistent, curl_multi_worker_t* multi,
                            load_state_t* load_state, blob_queue_t* blob_queue,
                            std::shared_ptr<lgo::scroll_t> viewer_div, std::string* pos_ptr,
                            std::string pos) -> void
{
    viewer_div->set_scroll_offset({});
    *pos_ptr = pos;
    list(engine, persistent, multi, load_state, blob_queue, viewer_div, pos_ptr);
    return;
}

namespace
{
    auto paste_dialog(lgo::engine_t* engine, GUI_persistent_t* persistent, load_state_t* state,
                      std::string* pos_ptr, std::string destination) -> void
    {
        const auto clipboard{persistent->m_clipboard};
        persistent->m_dialog_queue.push_back([=]
        {
            if (!clipboard)
            {
                persistent->m_dialog = std::make_unique<lgo::modal_dialog_t>(
                    engine, state->m_progress_column->get_depth_tracker(), "貼上",
                    std::vector<std::string>{"請先剪下或複製一個檔案或資料夾。"},
                    std::vector<std::pair<std::string, std::string>>{});
                persistent->m_dialog_done = [](bool, const auto&) { return true; };
                return;
            }
            if (state->m_session != clipboard->session || clipboard->session->clearing ||
                persistent->m_cached_session != state->m_session ||
                persistent->m_breadcrumb_folder != destination || !pos_ptr || *pos_ptr != destination)
            {
                if (persistent->m_directory_status)
                    persistent->m_directory_status->set_text("目錄或空間已變更，請重新貼上");
                return;
            }
            persistent->m_dialog = std::make_unique<lgo::modal_dialog_t>(
                engine, state->m_progress_column->get_depth_tracker(),
                clipboard->copy ? "複製到目前資料夾" : "剪下並貼上",
                std::vector<std::string>{"項目：" + clipboard->entity.at("name").get<std::string>(),
                    "目的地：目前顯示的資料夾"},
                std::vector<std::pair<std::string, std::string>>{}, "貼上");
            persistent->m_dialog_done = [=](bool accepted, const auto&)
            {
                if (!accepted) return true;
                if (state->m_session != clipboard->session || clipboard->session->clearing)
                {
                    persistent->m_dialog->error("空間已變更，請重新剪下或複製");
                    return false;
                }
                if (persistent->m_cached_session != state->m_session ||
                    persistent->m_breadcrumb_folder != destination || !pos_ptr || *pos_ptr != destination)
                {
                    persistent->m_dialog->error("目前顯示的資料夾已變更，請取消並重新貼上");
                    return false;
                }
                if (!persistent->m_clipboard || persistent->m_clipboard->session != clipboard->session ||
                    persistent->m_clipboard->entity.at("id") != clipboard->entity.at("id"))
                {
                    persistent->m_dialog->error("來源項目已移除，請取消並重新剪下或複製");
                    return false;
                }
                begin_directory_task(state, clipboard->session,
                    clipboard->copy ? "directory-copy" : "directory-move", clipboard->source,
                    clipboard->entity, destination, clipboard->entity.at("name").get<std::string>());
                if (!clipboard->copy && persistent->m_clipboard &&
                    persistent->m_clipboard->session == clipboard->session &&
                    persistent->m_clipboard->entity.at("id") == clipboard->entity.at("id") &&
                    !persistent->m_clipboard->copy)
                    persistent->m_clipboard.reset();
                return true;
            };
        });
    }

    auto trigger_paste(lgo::engine_t* engine, GUI_persistent_t* persistent, load_state_t* load_state,
                       std::string* pos, bool show_empty_dialog) -> void
    {
        if (!load_state || !load_state->m_session || load_state->m_session->clearing || persistent->m_switching)
            return;
        if (persistent->m_breadcrumb_folder.empty() || persistent->m_breadcrumb_folder != *pos ||
            persistent->m_cached_session != load_state->m_session)
        {
            if (persistent->m_directory_status)
                persistent->m_directory_status->set_text("目錄切換中，請稍候");
            return;
        }
        const bool has_internal{
            persistent->m_clipboard && persistent->m_clipboard->session == load_state->m_session};
        const bool os_newer{!has_internal ||
                            clipboard_sequence() != persistent->m_clipboard->clipboard_seq};
        if (os_newer)
        {
            const auto os_clip{clipboard_dropped_files()};
            if (os_clip.status == os_clipboard_status_t::busy_error)
            {
                if (persistent->m_directory_status)
                    persistent->m_directory_status->set_text("無法讀取系統剪貼簿，請稍後重試");
                return;
            }
            if (os_clip.status == os_clipboard_status_t::ok_files)
            {
                const auto plan{plan_upload_drop(os_clip.files)};
                if (!plan.accepted_paths.empty())
                    begin_upload_batch(load_state, load_state->m_session, plan.accepted_paths, *pos);
                return;
            }
        }
        if (has_internal || show_empty_dialog)
            paste_dialog(engine, persistent, load_state, pos, *pos);
    }

    auto rename_dialog(lgo::engine_t* engine, GUI_persistent_t* persistent, load_state_t* state,
                       std::shared_ptr<storage_session_t> session, std::string source,
                       nlohmann::json entry) -> void
    {
        persistent->m_dialog_queue.push_back([=]
        {
            if (state->m_session != session || session->clearing) return;
            persistent->m_dialog = std::make_unique<lgo::modal_dialog_t>(
                engine, state->m_progress_column->get_depth_tracker(), "改名",
                std::vector<std::string>{},
                std::vector<std::pair<std::string,std::string>>{{"名稱",entry.at("name")}}, "改名");
            persistent->m_dialog_done = [=](bool accepted,const std::vector<std::string>& values)
            {
                if (!accepted) return true;
                try
                {
                    if (state->m_session!=session || session->clearing)
                        throw std::runtime_error{"空間已變更，請取消並重新操作"};
                    directory_validate_name(values.front());
                    begin_directory_task(state,session,"directory-rename",source,entry,{},values.front());
                    return true;
                }
                catch (const std::exception& error)
                {persistent->m_dialog->error(error.what());return false;}
            };
        });
    }

    auto delete_dialog(lgo::engine_t* engine, GUI_persistent_t* persistent, load_state_t* state,
                       std::shared_ptr<storage_session_t> session, std::string source,
                       nlohmann::json entry) -> void
    {
        persistent->m_dialog_queue.push_back([=]
        {
            if (state->m_session != session || session->clearing) return;
            persistent->m_dialog = std::make_unique<lgo::modal_dialog_t>(
                engine, state->m_progress_column->get_depth_tracker(), "刪除檔案或資料夾",
                std::vector<std::string>{"項目：" + entry.at("name").get<std::string>(),
                    "將永久刪除此項目及所有子內容，無法復原。"},
                std::vector<std::pair<std::string, std::string>>{}, "刪除");
            persistent->m_dialog_done = [=](bool accepted, const auto&)
            {
                if (accepted)
                {
                    if (state->m_session != session || session->clearing)
                    { persistent->m_dialog->error("空間已變更，請取消並重新操作"); return false; }
                    begin_directory_task(state, session, "directory-delete", source, entry, {}, entry.at("name").get<std::string>());
                }
                return true;
            };
        });
    }

    auto apply_directory_selection(GUI_persistent_t* persistent,
                                   std::optional<std::size_t> next_index) -> void
    {
        auto set_row_color = [&](std::size_t idx, bool selected)
        {
            if (idx >= persistent->m_visible_row_widgets.size()) return;
            const auto& row{persistent->m_visible_row_widgets[idx]};
            if (row.label)
                row.label->set_idle_color(
                    selected ? lgo::theme_accent_hover
                             : (row.is_folder ? lgo::theme_warning : lgo::theme_text));
            if (row.size_label)
                row.size_label->set_color(selected ? lgo::theme_accent_hover : lgo::theme_text_muted);
        };
        if (persistent->m_selected_index && *persistent->m_selected_index != next_index)
            set_row_color(*persistent->m_selected_index, false);
        persistent->m_selected_index = next_index;
        if (next_index)
            set_row_color(*next_index, true);
    }

    auto render_directory_entries(lgo::engine_t* engine, GUI_persistent_t* persistent, curl_multi_worker_t* multi,
                                load_state_t* load_state, blob_queue_t* blob_queue,
                                const std::shared_ptr<lgo::scroll_t>& viewer_div, std::string* pos,
                                bool preserve_scroll = true) -> void
    {
        if (!load_state->m_progress_column || !viewer_div) return;
        const auto offset{preserve_scroll ? viewer_div->scroll_offset() : lgo::size_2D{}};
        auto contents{std::make_shared<lgo::divy_flex_soft_t>(engine, load_state->m_progress_column->get_depth_tracker(),
            storage_content_depth, lgo::pos_2D{}, lgo::size_1D{viewer_div->view_size().x}, lgo::std_margin,
            lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top})};
        persistent->m_visible_entries = filter_directory_entries(persistent->m_cached_entries, persistent->m_search_query);
        persistent->m_visible_row_widgets.clear();
        persistent->m_visible_row_widgets.reserve(persistent->m_visible_entries.size());
        if (persistent->m_selected_index && *persistent->m_selected_index >= persistent->m_visible_entries.size())
        {
            if (persistent->m_visible_entries.empty())
                persistent->m_selected_index.reset();
            else
                persistent->m_selected_index = persistent->m_visible_entries.size() - 1;
        }
        auto session{persistent->m_cached_session};
        const auto source{persistent->m_cached_source};
        auto build = [=, rows = std::map<std::string, std::uint64_t>{}, next = std::size_t{}]() mutable
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{2};
            for (std::size_t count{};
                 next < persistent->m_visible_entries.size() && count < 64 &&
                 (count == 0 || std::chrono::steady_clock::now() < deadline);
                 ++count)
            {
                const auto vis_idx = next++;
            const auto& item{persistent->m_visible_entries[vis_idx]};
            if (item.source_index >= persistent->m_cached_entries_json.size()) continue;
            const auto& entry{persistent->m_cached_entries_json[item.source_index]};
            const bool folder{item.type == "folder"};
            const auto& id{item.id};
            const auto& name{item.name};
            const bool selected{persistent->m_selected_index && *persistent->m_selected_index == vis_idx};
            const auto row_id{contents->add_object<lgo::divy_flex_soft_t>(storage_content_depth,
                lgo::size_1D{viewer_div->view_size().x}, lgo::std_margin,
                lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top})};
            rows.emplace(id, row_id);
            auto row{contents->get_object_shared<lgo::divy_flex_soft_t>(row_id)};
            const bool compact = engine->get_window_size().x < storage_compact_width;
            const auto line = lgo::font_preference_t::default_get()[0]->leading_get() + 2;
            const auto height = compact ? line * 2 + lgo::std_margin.x : line;
            auto columns{row->add_object_shared<directory_columns_t>(
                storage_content_depth, lgo::size_2D{row->get_size().x, height}, compact, true)};
            const auto item_color{selected ? lgo::theme_accent_hover : (folder ? lgo::theme_warning : lgo::theme_text)};
            auto label{columns->add_object_ghost_shared<lgo::button_text_t<lgo::text_line_scroll_std_t>>(
                storage_content_depth, [=, viewer = std::weak_ptr{viewer_div}]
                {
                    if (auto target{viewer.lock()}; folder && target)
                    {
                        persistent->m_selected_index = vis_idx;
                        folder_button_callback(engine, persistent, multi, load_state, blob_queue, target, pos, id);
                    }
                    else
                    {
                        apply_directory_selection(persistent, vis_idx);
                    }
                },
                name, item_color, lgo::size_1D{0})};
            auto size_label{columns->add_object_ghost_shared<lgo::text_line_std_t>(
                storage_content_depth, file_size_text(item.size),
                selected ? lgo::theme_accent_hover : lgo::theme_text_muted, lgo::size_1D{0})};
            persistent->m_visible_row_widgets.push_back({label, size_label, folder});
            auto actions{columns->add_object_ghost_shared<lgo::divx_soft_t>(
                storage_content_depth, lgo::div_create_from_member{},
                lgo::size_1D{lgo::font_preference_t::default_get()[0]->leading_get()}, lgo::std_margin,
                lgo::size_1D{0},
                lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top})};
            actions->add_object<progress_button_t>(storage_content_depth, [=]
                {
                    if (folder) folder_download_callback(load_state, name, id);
                    else file_download_callback(load_state, name, id);
                }, "下載", lgo::theme_accent_hover, lgo::size_1D{32});
            auto separator = [&]
            {
                actions->add_object<lgo::std_liney_t>(storage_content_depth,
                    lgo::size_1D{lgo::font_preference_t::default_get()[0]->leading_get()}, lgo::theme_border);
            };
            separator();
            actions->add_object<progress_button_t>(storage_content_depth, [=]
                { persistent->m_clipboard = GUI_persistent_t::clipboard_t{session, source, entry, false, clipboard_sequence()}; },
                "剪下", lgo::theme_accent_hover, lgo::size_1D{32});
            separator();
            actions->add_object<progress_button_t>(storage_content_depth, [=]
                { persistent->m_clipboard = GUI_persistent_t::clipboard_t{session, source, entry, true, clipboard_sequence()}; },
                "複製", lgo::theme_accent_hover, lgo::size_1D{32});
            separator();
            actions->add_object<progress_button_t>(storage_content_depth, [=]
                { delete_dialog(engine, persistent, load_state, session, source, entry); },
                "刪除", lgo::theme_danger, lgo::size_1D{32});
            separator();
            actions->add_object<progress_button_t>(storage_content_depth, [=]
                { rename_dialog(engine, persistent, load_state, session, source, entry); },
                "改名", lgo::theme_accent_hover, lgo::size_1D{32});
            separator();
            auto update = actions->add_object_shared<progress_button_t>(storage_content_depth, [=]
                { begin_directory_task(load_state, session, "directory-upgrade", source, entry, {}, name); },
                "更新", lgo::theme_accent_hover, lgo::size_1D{32});
            update->set_enabled(entry.at("version_min") != storage_format::current_version, "已是最新格式");
            auto time_label = columns->add_object_ghost_shared<lgo::text_line_std_t>(
                storage_content_depth, entry_time_text(entry), lgo::theme_text_muted, lgo::size_1D{0});
            columns->columns(label, size_label, time_label, actions);
            row->add_object<lgo::std_linex_t>(
                storage_content_depth, row->space_x(lgo::std_margin), lgo::theme_border);
            }
            if (next < persistent->m_visible_entries.size()) return;
            persistent->m_directory_rows = std::move(rows);
            viewer_div->set_content(std::move(contents));
            viewer_div->set_scroll_offset(offset);
            persistent->m_directory_status->set_text("");
            persistent->m_listing_builder.reset();
        };
        persistent->m_listing_builder = std::make_shared<std::function<void()>>(std::move(build));
    }
}

auto list(lgo::engine_t* engine, GUI_persistent_t* persistent, curl_multi_worker_t* multi,
          load_state_t* load_state, blob_queue_t* blob_queue, std::shared_ptr<lgo::scroll_t> viewer_div,
          std::string* pos) -> void
{
    persistent->m_folder_update->set_enabled(false,"目前資料夾尚未載入完成");
    persistent->m_folder_download->set_enabled(false,"目前資料夾尚未載入完成");
    persistent->m_folder_copy->set_enabled(false,"目前資料夾尚未載入完成");
    // Use `=` instead of `{}`: `nlohmann::json{ expr }` invokes the `std::initializer_list` constructor
    // and wraps the returned array into a 1-element outer array `[expr]`.
    if(persistent->m_listing_builder){*persistent->m_listing_builder={};persistent->m_listing_builder.reset();}
    const auto generation{++persistent->m_listing_generation};
    for (auto& pending : persistent->m_listings)
        pending.control->cancel();
    auto session{load_state->m_session};
    if (!session)
    {
        persistent->m_reset_view();
        persistent->m_directory_status->set_text("請先登入");
        return;
    }
    if (session->clearing)
    {
        auto contents{std::static_pointer_cast<lgo::divy_flex_soft_t>(viewer_div->content())};
        contents->clear_state();
        contents->set_size({viewer_div->view_size().x,0});
        viewer_div->set_scroll_offset({});
        persistent->m_directory_status->set_text("清除中");
        return;
    }
    auto control{std::make_shared<request_control_t>()};
    control->retry_limit = load_state->m_settings.network_retries;
    auto future{std::async(std::launch::async,
                           [target = *pos, session, control]() mutable
                           {
                               google_easy_t request;
                               if (session)
                                   request.m_account_context = session->account;
                               request.control_set(control);
                               auto entries = list_folder_content(request, &target, session.get());
                               for (auto& entry : entries)
                               {
                                   const auto summary = storage_format::summarize(entry.at("id"),entry.at("type"),
                                       [&](const std::string& id) {
                                           session->bind(request,id);
                                           auto value = blob_get_run(request,id,"name,description");
                                           const auto name = nlohmann::json::parse(value.at("name").get<std::string>());
                                           session->observe(id,name,nlohmann::json::parse(value.at("description").get<std::string>()));
                                           return value;
                                       });
                                   entry["size"] = summary.size;
                                   entry["version_min"] = summary.minimum;
                                   if (summary.name.contains("time")) entry["time"] = summary.name.at("time");
                                   else entry.erase("time");
                               }
                               const auto summary = storage_format::summarize(target,"folder",[&](const std::string& id)
                               {
                                   session->bind(request,id);
                                   auto value = blob_get_run(request,id,"name,description");
                                   session->observe(id,nlohmann::json::parse(value.at("name").get<std::string>()),
                                       nlohmann::json::parse(value.at("description").get<std::string>()));
                                   return value;
                               });
                               auto current = summary.name;
                               current["id"] = target;
                               current["type"] = "folder";
                               current["size"] = summary.size;
                               current["version_min"] = summary.minimum;
                               if (target==session->root) current["name"] = session->address;
                               auto path = nlohmann::json::array();
                               std::set<std::string> visited;
                               auto ancestor{target};
                               // Read actual parent metadata in the listing worker. Navigation
                               // history becomes stale after moving a folder or restoring tasks.
                               while (session && ancestor != session->root && ancestor != "null")
                               {
                                   if (!visited.insert(ancestor).second)
                                       throw std::runtime_error{"資料夾的父目錄形成循環"};
                                   session->bind(request,ancestor);
                                   const auto data = blob_get_run(request, ancestor, "name");
                                   const auto metadata = nlohmann::json::parse(data.at("name").get<std::string>());
                                   session->observe(ancestor,metadata);
                                   path.push_back({{"id", ancestor}, {"name", metadata.at("name")}});
                                   ancestor = metadata.at("parent").get<std::string>();
                               }
                               if (session && ancestor == session->root)
                                   path.push_back({{"id", session->root}, {"name", session->address}});
                               std::reverse(path.begin(), path.end());
                               return nlohmann::json{{"entries", std::move(entries)}, {"path", std::move(path)}, {"current",std::move(current)}};
                           })};
    persistent->m_directory_status->set_text("目錄更新中");
    const auto source{*pos};
    auto apply = [=](nlohmann::json result)
    {
        auto path{std::make_shared<lgo::divx_flex_soft_t>(engine, load_state->m_progress_column->get_depth_tracker(),
            storage_content_depth, lgo::pos_2D{},
            lgo::size_1D{lgo::font_preference_t::default_get()[0]->leading_get()}, lgo::std_margin,
            lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::center})};
        std::vector<std::string> ancestors;
        for (const auto& ancestor : result.at("path"))
        {
            if (path->len().x)
            {
                // A new text_line_flex_std_t measures its deferred glyphs as
                // zero width here. Measure a loaded label before sizing its clip.
                auto separator{path->add_object_shared<lgo::text_line_std_t>(
                    storage_content_depth, ">", lgo::theme_text_muted, lgo::size_1D{0})};
                separator->set_size(separator->get_text_size());
            }
            const auto id{ancestor.at("id").get<std::string>()};
            ancestors.push_back(id);
            auto button{path->add_object_shared<progress_button_t>(
                storage_content_depth, [=, viewer = std::weak_ptr{viewer_div}]
                {
                    if (auto target{viewer.lock()}; target && load_state->m_session == session &&
                        !persistent->m_switching && session && !session->clearing)
                        folder_button_callback(engine, persistent, multi, load_state, blob_queue, target, pos, id);
                }, ancestor.at("name").get<std::string>(), lgo::theme_accent_hover, lgo::size_1D{0})};
            button->set_size(button->get_text_size());
            button->set_tooltip("前往資料夾："+ancestor.at("name").get<std::string>());
        }
        if (!ancestors.empty()) ancestors.pop_back();
        persistent->m_breadcrumb_ancestors = std::move(ancestors);

        std::vector<nlohmann::json> cached_json;
        std::vector<directory_entry_info_t> cached_entries;
        const auto& raw_entries = result.at("entries");
        cached_json.reserve(raw_entries.size());
        cached_entries.reserve(raw_entries.size());
        for (const auto& entry : raw_entries)
        {
            const auto type{entry.at("type").get<std::string>()};
            if (type != "folder" && type != "file") throw lgo::internal_error_t{"obj type"};
            const auto idx{cached_json.size()};
            const auto id{entry.at("id").get<std::string>()};
            const auto name{entry.at("name").get<std::string>()};
            const auto sz{entry.at("size").get<std::uint64_t>()};
            cached_json.push_back(entry);
            cached_entries.push_back({idx, id, name, type, sz});
        }
        const bool same_path{persistent->m_breadcrumb_folder == source};
        if (!same_path) persistent->m_selected_index.reset();
        persistent->m_cached_entries_json = std::move(cached_json);
        persistent->m_cached_entries = std::move(cached_entries);
        persistent->m_cached_source = source;
        persistent->m_cached_session = session;

        persistent->m_current_folder = result.at("current");
        persistent->m_current_session = session;
        const auto path_offset{persistent->m_breadcrumbs->scroll_offset()};
        persistent->m_breadcrumbs->set_content(std::move(path));
        persistent->m_breadcrumb_folder = source;
        persistent->m_breadcrumbs->set_scroll_offset(same_path ? path_offset : lgo::size_2D{});
        render_directory_entries(engine, persistent, multi, load_state, blob_queue, viewer_div, pos, same_path);
    };
    persistent->m_listings.push_back({generation, session, control, std::move(future), std::move(apply)});
    return;
}

auto home(lgo::engine_t* engine, lgo::state_t* state, GUI_persistent_t* persistent,
          std::shared_ptr<lgo::divy_soft_t>* progress_column, load_state_t* load_state,
          curl_multi_worker_t* multi, blob_queue_t* blob_queue, std::string* pos) -> void
{
    const auto tooltips = lgo::button_tooltip_t::shared(engine);
    tooltips->set_descriptions([](std::string_view label)
    {
        static const std::map<std::string_view,std::string_view> hints{
            {"更新","將此檔案或資料夾內的 blob 格式更新到最新版本。"},
            {"下載","選擇本機目的地資料夾，下載此項目及其子內容。"},
            {"剪下","選取此項目；到目的資料夾按「貼上」後才會移動。"},
            {"複製","選取此項目；到目的資料夾按「貼上」建立獨立副本。"},
            {"改名","變更檔案或資料夾名稱，保留內容與時間。"},
            {"刪除","確認後永久刪除此項目及全部子內容。"},
            {"貼上","將已剪下或複製的項目貼到目前資料夾。"},
            {"重新整理","重新載入目前資料夾，並重試預備 blob 佇列。"},
            {"設定","開啟設定，調整路徑、網路重試與傳輸選項。"},
            {"新增資料夾","在目前資料夾建立新的空白資料夾。"},
            {"上傳資料夾","選取本機資料夾，遞迴上傳到目前資料夾。"},
            {"上傳檔案","選取一個或多個本機檔案，上傳到目前資料夾。"},
            {"清除","確認後永久刪除目前空間所有關聯服務帳戶的全部 Drive 檔案。"},
            {"清除全部","依確認文字執行清除；共用服務帳戶的其他空間也可能受影響。"},
            {"空間","開啟空間與帳戶選單。"},
            {"刪除記錄","刪除目前日誌資料夾的舊記錄，保留目前 session 的日誌。"},
            {"登入","登入此空間並瀏覽其根目錄。"},
            {"登出","登出此空間，保存並暫停其未完成工作。"},
            {"編輯","管理此空間關聯的服務帳戶。"},
            {"移除","移除所選的本機設定、授權或關聯；不刪除雲端資源。"},
            {"使用","使用所選的帳戶或資源，繼續目前操作。"},
            {"新增空間","建立新的具名空間。"},
            {"新增帳戶","為此空間選取或建立服務帳戶。"},
            {"新增使用者","開啟瀏覽器，新增 Google 使用者授權。"},
            {"新增專案","建立新的 Google Cloud 專案。"},
            {"擴充並行","選擇 Google 使用者，建立專案與服務帳戶並關聯到空間。"},
            {"繼續配置","使用已保存的帳戶與進度，繼續尚未完成的配置。"},
            {"返回","返回上一層選單。"},
            {"上一頁","顯示上一頁連線狀態。"},
            {"下一頁","顯示下一頁連線狀態。"},
            {"暫停","保存目前進度並暫停此傳輸。"},
            {"繼續","從已保存的進度繼續此傳輸。"},
            {"重試","重試目前失敗的操作。"},
            {"取消","取消本次操作。"},
            {"確定","確認本次操作。"},
            {"刪除並下載","刪除已有的本機目的地，再開始下載。"}};
        const auto found = hints.find(label);
        return found==hints.end() ? std::string{label} : std::string{found->second};
    });

    storage_gui_thread_set();
    if (persistent->m_close_accounts) persistent->m_close_accounts();
    if (persistent->m_shortcut_key && persistent->m_engine)
        persistent->m_engine->callback_key_remove(std::exchange(persistent->m_shortcut_key, nullptr));
    persistent->m_engine = engine;
    persistent->m_account_buttons.clear();
    state->clear_state();
    engine->cursor_highlight_set(true);
    // Phones: the toolbar gets its own scrollable row under the title, the status
    // its own line, and transfers move below the full-width file browser.
    const bool compact{engine->get_window_size().x < storage_compact_width};
    auto main_div{state->add_object_shared<lgo::divy_hard_t>(
        lgo::depth_range_t{0.2f, 1.0f}, lgo::pos_2D{0, 0}, engine->get_window_size(), lgo::size_1D{0},
        lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top})};

    auto menu_left{main_div->add_object_ghost_shared<lgo::divx_soft_t>(
        storage_content_depth, lgo::div_create_from_member{}, lgo::std_forward, lgo::std_margin,
        main_div->space_x(lgo::std_margin),
        lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::center})};
    menu_left->add_object<lgo::text_line_std_t>(storage_content_depth, "lingogoogol Drive", lgo::theme_text,
                                                main_div->space_x(lgo::std_margin));

    auto menu_right{main_div->add_object_shared<lgo::divx_soft_t>(
        storage_content_depth, lgo::div_create_from_member{}, lgo::std_forward, lgo::std_margin,
        main_div->space_x(lgo::std_margin),
        lgo::alignment_2D{lgo::alignment_x::right, lgo::alignment_y::center})};
    // A horizontal scroll_t reserves 8 pixels under its content for the bar.
    constexpr std::int64_t toolbar_height{32 + 8};
    std::shared_ptr<lgo::scroll_t> toolbar;
    std::shared_ptr<lgo::divx_flex_soft_t> toolbar_items;
    if (compact)
    {
        toolbar = main_div->add_object_shared<lgo::scroll_t>(storage_content_depth,
            lgo::size_2D{main_div->space_x(lgo::std_margin).x, toolbar_height}, lgo::scroll_axes_t::x, lgo::std_margin);
        toolbar_items = std::make_shared<lgo::divx_flex_soft_t>(engine, state->get_depth_tracker(),
            storage_content_depth, lgo::pos_2D{}, lgo::size_1D{lgo::std_forward.x}, lgo::std_margin,
            lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::center});
        persistent->m_directory_status = main_div->add_object_shared<lgo::text_line_scroll_t>(
            storage_content_depth, "", lgo::size_2D{main_div->space_x(lgo::std_margin).x, lgo::std_forward.x},
            lgo::std_red_light, lgo::std_margin, lgo::font_preference_t::default_get(), lgo::std_red_light,
            lgo::alignment_2D{lgo::alignment_x::left,lgo::alignment_y::center});
    }
    else
        persistent->m_directory_status = menu_right->add_object_shared<lgo::text_line_scroll_t>(
            storage_content_depth, "", lgo::size_2D{std::clamp<std::int64_t>(
                menu_right->get_size().x-40-7*(lgo::button_classic_std_impl_t::size.x+lgo::std_margin.x),
                0,320),lgo::std_forward.x}, lgo::std_red_light,
            lgo::std_margin, lgo::font_preference_t::default_get(), lgo::std_red_light,
            lgo::alignment_2D{lgo::alignment_x::right,lgo::alignment_y::center});
    auto header_line = main_div->add_object_shared<lgo::std_linex_t>(
        storage_content_depth, main_div->space_x(lgo::std_margin), lgo::theme_border);
    const auto base_leading{lgo::font_preference_t::default_get()[0]->leading_get()};
    const auto leading = base_leading;
    const auto bottom_height = [leading](std::int64_t height)
        { return std::clamp<std::int64_t>(height / 4, 3 * leading, 240); };
    const auto telemetry_reserve{lgo::std_line_size.x + base_leading + 2 * lgo::std_margin.x};
    auto work_init_size{main_div->space_2D(lgo::std_margin)};
    work_init_size.y = std::max<std::int64_t>(0, work_init_size.y - telemetry_reserve);
    if (compact) work_init_size.y = std::max<std::int64_t>(0,
        work_init_size.y - bottom_height(engine->get_window_size().y) - 2 * lgo::std_margin.x);
    auto work_div{main_div->add_object_shared<lgo::divx_soft_t>(
        storage_content_depth, work_init_size, lgo::std_margin,
        lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top})};

    std::shared_ptr<lgo::std_linex_t> bottom_line;
    std::shared_ptr<lgo::divy_soft_t> bottom_div;
    std::shared_ptr<lgo::divx_soft_t> state_row;
    if (compact)
    {
        bottom_line = main_div->add_object_shared<lgo::std_linex_t>(
            storage_content_depth, main_div->space_x(lgo::std_margin), lgo::theme_border);
        bottom_div = main_div->add_object_shared<lgo::divy_soft_t>(storage_content_depth,
            lgo::size_2D{main_div->space_x(lgo::std_margin).x, bottom_height(engine->get_window_size().y)},
            lgo::std_margin, lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top});
        *progress_column = bottom_div->add_object_shared<lgo::divy_soft_t>(storage_content_depth,
            lgo::size_2D{bottom_div->space_x(lgo::std_margin).x,
                bottom_div->get_size().y - leading - 2 * lgo::std_margin.x},
            lgo::std_margin, lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top}, true);
        state_row = bottom_div->add_object_shared<lgo::divx_soft_t>(storage_content_depth,
            lgo::size_2D{bottom_div->space_x(lgo::std_margin).x, leading}, lgo::std_margin,
            lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::center});
    }
    const auto left_alignment = lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top};
    const auto left_size = lgo::size_2D{0x100, work_div->space_y(lgo::std_margin).x};
    auto left_column{compact ? work_div->add_object_ghost_shared<lgo::divy_soft_t>(
        storage_content_depth, left_size, lgo::std_margin, left_alignment)
        : work_div->add_object_shared<lgo::divy_soft_t>(
        storage_content_depth, left_size, lgo::std_margin, left_alignment)};
    auto state_div{left_column->add_object_shared<lgo::divy_flex_soft_t>(
        storage_content_depth, lgo::size_1D{0x100}, lgo::std_margin,
        lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top})};
    const auto diagnostic = [&](std::string text, std::int64_t compact_width)
    {
        if (compact)
            return state_row->add_object_shared<lgo::text_line_std_t>(
                storage_content_depth, std::move(text), lgo::theme_text_muted, lgo::size_1D{compact_width});
        return state_div->add_object_shared<lgo::text_line_std_t>(
            storage_content_depth, std::move(text), lgo::theme_text_muted, lgo::size_1D{0x100});
    };

    persistent->m_frame_rate = diagnostic("frame_rate: evaluating...", 120);
    // The main application loop pauses during interactive resizing; update FPS before each repaint.
    engine->callback_frame_rate_set(
        [frame_rate = std::weak_ptr{persistent->m_frame_rate}](std::uint64_t rate)
        {
            if (auto label{frame_rate.lock()})
            {
                auto text{"frame_rate: " + std::to_string(rate)};
                if (label->get_text() != text)
                {
                    label->set_text(std::move(text));
                }
            }
        });
    persistent->m_blob_queue_cycle_rate = diagnostic("blob_queue_cycle_rate: evaluating...", 0);
    persistent->m_blob_queue_count = diagnostic("blob_queue_count: evaluating...", 216);
    persistent->m_queue_overflow_text = state_div->add_object_shared<lgo::text_line_std_t>(
        storage_content_depth, "", lgo::theme_warning, lgo::size_1D{0x100});
    state_div->add_object<lgo::text_line_std_t>(
        storage_content_depth, "拖曳檔案或資料夾至此視窗即可上傳", lgo::theme_text_muted, lgo::size_1D{0x100});
    auto batch_row_top{state_div->add_object_shared<lgo::divx_soft_t>(
        storage_content_depth, lgo::size_2D{0x100, 28}, lgo::std_margin,
        lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::center})};
    batch_row_top->add_object<lgo::button_classic_t>(
        storage_content_depth,
        [load_state] { batch_pause_all(*load_state); },
        "全部暫停", lgo::size_2D{124, 28}, lgo::theme_surface_elevated, lgo::size_1D{1}, lgo::theme_border);
    batch_row_top->add_object<lgo::button_classic_t>(
        storage_content_depth,
        [load_state] { batch_resume_all(*load_state); },
        "全部繼續", lgo::size_2D{124, 28}, lgo::theme_surface_elevated, lgo::size_1D{1}, lgo::theme_border);
    auto batch_row_bottom{state_div->add_object_shared<lgo::divx_soft_t>(
        storage_content_depth, lgo::size_2D{0x100, 28}, lgo::std_margin,
        lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::center})};
    batch_row_bottom->add_object<lgo::button_classic_t>(
        storage_content_depth,
        [load_state] { batch_clear_completed(*load_state); },
        "清除已完成", lgo::size_2D{124, 28}, lgo::theme_surface_elevated, lgo::size_1D{1}, lgo::theme_border);
    auto cancel_all_btn{batch_row_bottom->add_object_shared<lgo::button_classic_t>(
        storage_content_depth,
        [engine, state, persistent, load_state, multi]
        {
            persistent->m_dialog_queue.push_back(
                [engine, state, persistent, load_state, multi]
                {
                    persistent->m_dialog = std::make_unique<lgo::modal_dialog_t>(
                        engine, state->get_depth_tracker(), "取消全部工作",
                        std::vector<std::string>{"確定要取消目前所有進行中與排隊中的傳輸工作嗎？"},
                        std::vector<std::pair<std::string, std::string>>{}, "全部取消");
                    persistent->m_dialog_done = [load_state, multi](bool accepted, const auto&)
                    {
                        if (accepted)
                        {
                            batch_cancel_all(*load_state);
                            multi->interrupt();
                        }
                        return true;
                    };
                });
        },
        "全部取消", lgo::size_2D{124, 28}, lgo::theme_surface_elevated, lgo::size_1D{1}, lgo::theme_border)};
    cancel_all_btn->set_style(lgo::button_style_t::danger);
    left_column->add_object<lgo::std_linex_t>(storage_content_depth, lgo::size_1D{0x100}, lgo::theme_border);
    if (compact) left_column->hide();
    // Diagnostics have their own opaque panel. Fixed-width ghost columns used
    // to overflow into each other and into the transfer progress underneath.
    persistent->m_diagnostics_backdrop = state->add_object_shared<lgo::rect_t>(
        lgo::depth_range_t{.18f, .19f}, lgo::pos_2D{}, lgo::size_2D{},
        lgo::theme_surface);
    persistent->m_diagnostics_summary = state->add_object_shared<lgo::text_line_scroll_std_t>(
        lgo::depth_range_t{.16f, .17f}, lgo::pos_2D{}, "", lgo::theme_text, lgo::size_1D{400});
    persistent->m_load_easy_status.clear();
    for (std::size_t i{}; i < load_easy_count; ++i)
        persistent->m_load_easy_status.push_back(state->add_object_shared<lgo::text_line_scroll_std_t>(
            lgo::depth_range_t{.16f, .17f}, lgo::pos_2D{}, "", lgo::theme_text_muted, lgo::size_1D{400}));
    auto change_page = [persistent](int delta)
    {
        const auto count{(std::max(std::size_t{1},persistent->m_easy_status.size()) + persistent->m_diagnostics_page_size - 1) /
                         persistent->m_diagnostics_page_size};
        persistent->m_diagnostics_page = (persistent->m_diagnostics_page + count + delta) % count;
        persistent->show_diagnostics(persistent->m_diagnostics_visible);
    };
    persistent->m_diagnostics_previous = state->add_object_shared<lgo::button_classic_std_t>(
        lgo::depth_range_t{.16f, .17f}, lgo::pos_2D{}, [=] { change_page(-1); }, "上一頁");
    persistent->m_diagnostics_next = state->add_object_shared<lgo::button_classic_std_t>(
        lgo::depth_range_t{.16f, .17f}, lgo::pos_2D{}, [=] { change_page(1); }, "下一頁");
    persistent->m_diagnostics_page_text = state->add_object_shared<lgo::text_line_std_t>(
        lgo::depth_range_t{.16f, .17f}, lgo::pos_2D{}, "", lgo::theme_text, lgo::size_1D{400});
    persistent->layout_diagnostics(work_div->get_pos(), work_div->get_size());

    if (!compact)
        *progress_column = left_column->add_object_shared<lgo::divy_soft_t>(
        storage_content_depth, lgo::size_2D{0x100, std::max<std::int64_t>(0, left_column->space_y(lgo::std_margin).x)},
        lgo::std_margin, lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top}, true);
    (*progress_column)->smooth_children_set(true);
    load_state->m_progress_column = *progress_column;
    persistent->m_reserve_wait_text = (*progress_column)->add_object_shared<lgo::text_line_scroll_std_t>(
        storage_content_depth, "", lgo::theme_warning, lgo::size_1D{256}, false);
    persistent->m_reserve_wait_text->hide();
    std::shared_ptr<lgo::std_liney_t> column_line;
    if (!compact)
    {
        column_line = work_div->add_object_shared<lgo::std_liney_t>(
            storage_content_depth, work_div->space_y(lgo::std_margin), lgo::theme_border);
    }
    auto browser_div{work_div->add_object_shared<lgo::divy_soft_t>(
        storage_content_depth, work_div->space_2D(lgo::std_margin), lgo::std_margin,
        lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::top})};
    auto navigation = browser_div->add_object_shared<lgo::divx_soft_t>(storage_content_depth,
        lgo::size_2D{browser_div->space_x(lgo::std_margin).x,
            lgo::font_preference_t::default_get()[0]->leading_get()+8},lgo::size_1D{0},
        lgo::alignment_2D{lgo::alignment_x::left,lgo::alignment_y::center});
    persistent->m_breadcrumbs = navigation->add_object_shared<lgo::scroll_t>(
        storage_content_depth,lgo::size_2D{std::max<std::int64_t>(0,navigation->get_size().x-120),
            navigation->get_size().y},lgo::scroll_axes_t::x,lgo::std_margin);
    auto current_ready = [=]
    {
        return load_state->m_session && load_state->m_session==persistent->m_current_session &&
            !persistent->m_switching && !load_state->m_session->clearing && *pos==persistent->m_breadcrumb_folder;
    };
    persistent->m_folder_update = navigation->add_object_ghost_shared<progress_button_t>(storage_content_depth,[=]
    {
        if (!current_ready()) return;
        const auto& entry = persistent->m_current_folder;
        const auto source = *pos==load_state->m_session->root ? *pos : entry.at("parent").get<std::string>();
        begin_directory_task(load_state,load_state->m_session,"directory-upgrade",source,entry,{},entry.at("name"));
    },"更新",lgo::theme_accent_hover,lgo::size_1D{32});
    persistent->m_folder_download = navigation->add_object_ghost_shared<progress_button_t>(storage_content_depth,[=]
    {
        if (current_ready()) folder_download_callback(load_state,persistent->m_current_folder.at("name"),*pos);
    },"下載",lgo::theme_accent_hover,lgo::size_1D{32});
    persistent->m_folder_copy = navigation->add_object_ghost_shared<progress_button_t>(storage_content_depth,[=]
    {
        if (current_ready()) persistent->m_clipboard = GUI_persistent_t::clipboard_t{
            load_state->m_session,persistent->m_current_folder.at("parent"),persistent->m_current_folder,true, clipboard_sequence()};
    },"複製",lgo::theme_accent_hover,lgo::size_1D{32});
    persistent->m_folder_update->set_tooltip("將目前資料夾及全部子內容的 blob 格式更新到最新版本。");
    persistent->m_folder_download->set_tooltip("選擇本機目的地，下載目前資料夾及全部子內容。");
    persistent->m_folder_copy->set_tooltip("複製目前資料夾；到目的資料夾按「貼上」建立獨立副本。");
    const auto navigation_separator_height = lgo::font_preference_t::default_get()[0]->leading_get();
    auto navigation_line_1 = navigation->add_object_ghost_shared<lgo::std_liney_t>(
        storage_content_depth,lgo::size_1D{navigation_separator_height},lgo::theme_accent_hover);
    auto navigation_line_2 = navigation->add_object_ghost_shared<lgo::std_liney_t>(
        storage_content_depth,lgo::size_1D{navigation_separator_height},lgo::theme_accent_hover);
    auto layout_navigation = [nav=std::weak_ptr{navigation},
        line_1=std::weak_ptr{navigation_line_1},line_2=std::weak_ptr{navigation_line_2},persistent]
    {
        const auto navigation = nav.lock();
        const auto first_line = line_1.lock(), second_line = line_2.lock();
        if (!navigation || !first_line || !second_line) return;
        const auto button_gap = 2*lgo::std_margin.x+lgo::std_line_size.x;
        const auto actions_width = 3*32+2*button_gap;
        persistent->m_breadcrumbs->set_size({std::max<std::int64_t>(0,navigation->get_size().x-actions_width),
            navigation->get_size().y});
        const auto at = navigation->get_pos();
        for (const auto& [button,index] : std::array{
            std::pair{persistent->m_folder_update,0},std::pair{persistent->m_folder_download,1},std::pair{persistent->m_folder_copy,2}})
            button->set_pos({at.x+navigation->get_size().x-actions_width+index*(32+button_gap),
                at.y+(navigation->get_size().y-button->get_size().y)/2});
        for (const auto& [line,index] : std::array{std::pair{first_line,0},std::pair{second_line,1}})
        {
            const auto height = lgo::font_preference_t::default_get()[0]->leading_get();
            line->set_size({lgo::std_line_size.x,height});
            line->set_pos({at.x+navigation->get_size().x-actions_width+index*(32+button_gap)+32+lgo::std_margin.x,
                at.y+(navigation->get_size().y-height)/2});
        }
    };
    layout_navigation();
    const auto search_row_height{std::max<std::int64_t>(32, base_leading + 8)};
    auto search_row{browser_div->add_object_shared<lgo::divx_soft_t>(
        storage_content_depth, lgo::size_2D{browser_div->space_x(lgo::std_margin).x, search_row_height},
        lgo::std_margin, lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::center})};
    const auto search_input_width{std::max<std::int64_t>(
        120, search_row->get_size().x - lgo::button_classic_std_impl_t::size.x - lgo::std_margin.x)};
    auto search_box{search_row->add_object_shared<lgo::divx_soft_t>(
        storage_content_depth, lgo::size_2D{search_input_width, search_row_height}, lgo::size_1D{0},
        lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::center})};
    auto search_frame{state->add_object_shared<lgo::rect_border_t>(
        search_box->get_pos(), lgo::size_2D{search_input_width, search_row_height}, lgo::theme_bg,
        lgo::size_1D{1}, lgo::theme_border, lgo::depth_range_t{.45f, .50f})};
    persistent->m_search_input = search_box->add_object_shared<lgo::text_line_std_input_t>(
        lgo::depth_range_t{.20f, .35f}, "", state->get_focus(), lgo::theme_text,
        lgo::size_1D{search_input_width});
    search_row->add_object<lgo::button_classic_std_t>(
        storage_content_depth,
        [persistent]
        {
            if (persistent->m_search_input) persistent->m_search_input->set_text("");
            persistent->m_search_pending_query.clear();
            persistent->m_search_dirty = false;
            if (!persistent->m_search_query.empty())
            {
                persistent->m_search_query.clear();
                persistent->m_selected_index.reset();
                if (persistent->m_rerender_directory) persistent->m_rerender_directory();
            }
        },
        "清除搜尋");
    persistent->set_directory_header_font(load_state->m_settings.font_path);
    auto directory_header{browser_div->add_object_shared<directory_columns_t>(
        storage_content_depth, lgo::size_2D{browser_div->space_x(lgo::std_margin).x,
            persistent->m_directory_header_font[0]->leading_get()}, compact)};
    auto heading = [&](std::string text)
    {
        return directory_header->add_object_ghost_shared<lgo::text_line_t>(
            storage_content_depth, std::move(text), lgo::size_2D{}, lgo::size_1D{0},
            persistent->m_directory_header_font, lgo::theme_text_muted,
            lgo::alignment_2D{lgo::alignment_x::left, lgo::alignment_y::center});
    };
    auto name_heading{heading("檔名 (Ctrl+F 搜尋)")}, size_heading{heading("大小")};
    auto time_heading{heading("時間")}, actions_heading{heading("操作")};
    directory_header->columns(name_heading, size_heading, time_heading, actions_heading);
    auto viewer_div{browser_div->add_object_shared<lgo::scroll_t>(
        storage_content_depth, browser_div->space_2D(lgo::std_margin), lgo::scroll_axes_t::y, lgo::std_margin)};
    directory_header->set_size({viewer_div->view_size().x, directory_header->get_size().y});
    viewer_div->set_content(std::make_shared<lgo::divy_flex_soft_t>(engine, state->get_depth_tracker(),
        storage_content_depth, lgo::pos_2D{}, lgo::size_1D{viewer_div->view_size().x}, lgo::std_margin,
        lgo::alignment_2D{lgo::alignment_x::left,lgo::alignment_y::top}));

    auto telemetry_line = main_div->add_object_shared<lgo::std_linex_t>(
        storage_content_depth, main_div->space_x(lgo::std_margin), lgo::theme_border);
    persistent->m_telemetry_text = main_div->add_object_shared<lgo::text_line_scroll_std_t>(
        storage_content_depth, "準備中...", lgo::theme_text_muted, main_div->space_x(lgo::std_margin));
    persistent->m_last_telemetry_text = "準備中...";

    persistent->m_rerender_directory = [engine, persistent, multi, load_state, blob_queue, viewer_div, pos]
    {
        render_directory_entries(engine, persistent, multi, load_state, blob_queue, viewer_div, pos, true);
    };
    persistent->m_reset_view = [viewer_div, persistent]
    {
        // A completed future may still be waiting for the GUI to collect it.
        // Invalidate it even if cancellation arrived after its last HTTP request.
        ++persistent->m_listing_generation;
        if(persistent->m_listing_builder){*persistent->m_listing_builder={};persistent->m_listing_builder.reset();}
        persistent->m_breadcrumbs->set_content({});
        persistent->m_breadcrumb_folder.clear();
        persistent->m_breadcrumb_ancestors.clear();
        persistent->m_current_folder = {};
        persistent->m_current_session.reset();
        persistent->m_directory_rows.clear();
        persistent->m_cached_entries_json.clear();
        persistent->m_cached_entries.clear();
        persistent->m_visible_entries.clear();
        persistent->m_visible_row_widgets.clear();
        persistent->m_cached_source.clear();
        persistent->m_cached_session.reset();
        persistent->m_selected_index.reset();
        for (auto& listing : persistent->m_listings)
            listing.control->cancel();
        auto contents{std::static_pointer_cast<lgo::divy_flex_soft_t>(viewer_div->content())};
        contents->clear_state();
        contents->set_size({viewer_div->view_size().x,0});
        viewer_div->set_scroll_offset({});
    };
    persistent->m_refresh = [=] { list(engine, persistent, multi, load_state, blob_queue, viewer_div, pos); };
    load_state->m_on_directory_changed = [=](const directory_task_t& task)
    {
        bool reset_view{};
        if (task.m_kind == "directory-delete")
        {
            const auto ids = task.m_journal->field("delete_ids").value_or(nlohmann::json::array()).get<std::vector<std::string>>();
            if (persistent->m_clipboard && persistent->m_clipboard->session == task.m_session &&
                std::ranges::find(ids, persistent->m_clipboard->entity.at("id").get<std::string>()) != ids.end())
                persistent->m_clipboard.reset();
            const bool requested_deleted{std::ranges::find(ids, *pos) != ids.end()};
            if (requested_deleted || std::ranges::find(ids, persistent->m_breadcrumb_folder) != ids.end())
            {
                persistent->m_reset_view();
                if (requested_deleted) *pos = task.m_source;
                reset_view = true;
            }
            else if (persistent->m_breadcrumb_folder == task.m_source)
            {
                // Remove by stable ID, not name, from both cache and UI before async reload.
                std::erase_if(persistent->m_cached_entries_json, [&](const nlohmann::json& entry)
                {
                    return entry.contains("id") &&
                           std::ranges::find(ids, entry.at("id").get<std::string>()) != ids.end();
                });
                persistent->m_cached_entries.clear();
                for (std::size_t idx{}; idx < persistent->m_cached_entries_json.size(); ++idx)
                {
                    const auto& entry{persistent->m_cached_entries_json[idx]};
                    const auto type{entry.at("type").get<std::string>()};
                    persistent->m_cached_entries.push_back({
                        idx,
                        entry.at("id").get<std::string>(),
                        entry.at("name").get<std::string>(),
                        type,
                        entry.at("size").get<std::uint64_t>()
                    });
                }
                if (persistent->m_rerender_directory)
                {
                    persistent->m_rerender_directory();
                }
                else
                {
                    const auto row{persistent->m_directory_rows.find(task.m_entity.at("id").get<std::string>())};
                    if (row != persistent->m_directory_rows.end())
                    {
                        auto contents{std::static_pointer_cast<lgo::divy_flex_soft_t>(viewer_div->content())};
                        contents->remove_object(row->second);
                        persistent->m_directory_rows.erase(row);
                    }
                }
            }
        }
        if (task.m_kind=="directory-rename" && persistent->m_clipboard &&
            persistent->m_clipboard->session==task.m_session && persistent->m_clipboard->entity.at("id")==task.m_entity.at("id"))
            persistent->m_clipboard->entity["name"] = task.m_name;
        if (reset_view || task.m_kind=="directory-upgrade" || task.m_kind=="directory-rename" ||
            *pos == task.m_source || *pos == task.m_destination) persistent->m_refresh();
    };
    load_state->m_on_upload_linked = [engine, persistent, multi, load_state, blob_queue, pos,
                                      viewer = std::weak_ptr{viewer_div}](const std::string& uploaded_pos)
    {
        // Navigation already reloads other folders. Refresh only the visible destination
        // so completing an upload never navigates the user away from their current folder.
        if (*pos == uploaded_pos)
        {
            if (auto viewer_div{viewer.lock()})
            {
                list(engine, persistent, multi, load_state, blob_queue, viewer_div, pos);
            }
        }
    };

    auto center_div{state->add_object_shared<lgo::divy_hard_t>(
        lgo::depth_range_t{0.0f, 1.0f}, lgo::pos_2D{0, 0}, engine->get_window_size(), lgo::size_1D{0},
        lgo::alignment_2D{lgo::alignment_x::center, lgo::alignment_y::center})};

    load_state->m_confirm = [engine, state, persistent](std::string message, std::function<void(bool)> done)
    {
        persistent->m_dialog_queue.push_back(
            [=]
            {
                std::vector<std::string> lines;
                std::istringstream stream{message};
                std::string line;
                while (std::getline(stream, line))
                    lines.push_back(line);
                persistent->m_dialog = std::make_unique<lgo::modal_dialog_t>(
                    engine, state->get_depth_tracker(), "覆寫下載目的地", lines,
                    std::vector<std::pair<std::string, std::string>>{}, "刪除並下載");
                persistent->m_dialog_done = [done](bool accepted, const auto&)
                {
                    done(accepted);
                    return true;
                };
            });
    };
    load_state->m_settings_page = [=]
    {
        persistent->m_dialog_queue.push_back(
            [=]
            {
                const auto settings{load_state->m_settings};
                // Android bundles the font and signs in through its own OAuth
                // client, so the phone omits those two paths.
#if defined(__ANDROID__)
                constexpr bool device_paths{false};
#else
                constexpr bool device_paths{true};
#endif
                std::vector<std::pair<std::string, std::string>> fields{{"日誌資料夾", settings.logfile_path}};
                if (device_paths)
                {
                    fields.emplace_back("字型檔案", settings.font_path);
                    fields.emplace_back("Google 使用者用戶端設定", settings.account_path);
                }
                fields.insert(fields.end(), {
                        {"根目錄 ID 資料夾", settings.root_path},
                        {"網路失敗重試次數（整數或無限）",
                         settings.network_retries < 0 ? "無限" : std::to_string(settings.network_retries)},
                        {"記錄 HTTP 狀態碼（如 0,200,403；留空停用）", settings.http_log_codes},
                        {"worker 數量下限（傳輸時依帳戶數自動提高）", std::to_string(settings.worker_count)},
                        {"batch_size（1–100；傳輸時最多用 10）", std::to_string(settings.batch_size)},
                        {"幀率限制", std::to_string(settings.frame_rate_limit)},
                        {"預備補充共用在途上限", std::to_string(settings.reserve_in_flight_limit)}});
                persistent->m_dialog = std::make_unique<lgo::modal_dialog_t>(
                    engine, state->get_depth_tracker(), "設定", std::vector<std::string>{}, std::move(fields),
                    "確定", std::vector<std::pair<std::string,bool>>{
                        {"batch_request",settings.batch_request},
                        {google_batch_t::gzip_available() ? "batch_gzip" : "batch_gzip（此建置無 ZLIB）",
                         settings.batch_gzip && google_batch_t::gzip_available()},
                        {content_zstd_available() ? "content_zstd" : "content_zstd（此建置無 zstd）",
                         settings.content_zstd && content_zstd_available()},
                        {"有其他網路時不走手機熱點", settings.avoid_phone_network}});
                persistent->m_dialog->set_checkbox_enabled(1,google_batch_t::gzip_available());
                persistent->m_dialog->set_checkbox_enabled(2,content_zstd_available(), "此建置無 zstd");
                persistent->m_dialog->add_action("刪除記錄",[persistent]
                {
                    try
                    {
                        const auto active = std::filesystem::absolute(lgo::get_logfile_path()).lexically_normal();
                        std::uint64_t removed{};
                        for (const auto& entry : std::filesystem::directory_iterator{active.parent_path()})
                        {
                            // A session keeps its filename when changing log directories.
                            // Keep that name and aliases of the open file; never traverse
                            // subdirectories or follow links outside the log directory.
                            if (entry.path().filename()==active.filename() || entry.is_symlink() || !entry.is_regular_file()) continue;
                            if (entry.path().extension()!=".txt") continue;
                            if (std::filesystem::equivalent(entry.path(),active)) continue;
                            if (std::filesystem::remove(entry.path())) ++removed;
                        }
                        persistent->m_dialog->error("已刪除 "+std::to_string(removed)+" 份記錄");
                    }
                    catch (const std::exception& error) {persistent->m_dialog->error(error.what());}
                });
                persistent->m_dialog_done = [=](bool accepted, const std::vector<std::string>& shown)
                {
                    if (!accepted)
                        return true;
                    // Indices below are the desktop's field order.
                    auto values{shown};
                    if (!device_paths)
                        values.insert(values.begin() + 1, {load_state->m_settings.font_path, load_state->m_settings.account_path});
                    auto settings{load_state->m_settings};
                    try
                    {
                        for (std::size_t index{}; index < 5; ++index)
                            if (values[index].empty())
                                throw std::runtime_error{"路徑與重試次數不可留空"};
                        settings.logfile_path = values[0];
                        settings.font_path = values[1];
                        settings.account_path = values[2];
                        settings.root_path = values[3];
                        if (values[4] == "無限" || values[4] == "-1")
                            settings.network_retries = -1;
                        else
                        {
                            int count{};
                            const auto [end, error]{std::from_chars(
                                values[4].data(), values[4].data() + values[4].size(), count)};
                            if (error != std::errc{} || end != values[4].data() + values[4].size() ||
                                count < 0)
                                throw std::runtime_error{"重試次數必須是非負整數或無限"};
                            settings.network_retries = count;
                        }
                        settings.worker_count = storage_settings_t::parse_worker_count(values[6]);
                        settings.batch_size = storage_settings_t::parse_batch_size(values[7]);
                        settings.frame_rate_limit = storage_settings_t::parse_frame_rate_limit(values[8]);
                        settings.reserve_in_flight_limit = storage_settings_t::parse_reserve_in_flight_limit(values[9]);
                        settings.batch_request = values[10]=="true";
                        settings.batch_gzip = google_batch_t::gzip_available() && values[11]=="true";
                        settings.content_zstd = content_zstd_available() && values[12]=="true";
                        settings.avoid_phone_network = values[13]=="true";
                        settings.http_log_codes = values[5];
                        storage_settings_t::parse_http_log_codes(settings.http_log_codes);
                        if (persistent->m_apply_settings)
                            persistent->m_apply_settings(settings);
                        return true;
                    }
                    catch (const std::exception& error)
                    {
                        persistent->m_dialog->error(error.what());
                        return false;
                    }
                };
            });
    };
    load_state->m_clear_page = [=]
    {
        const auto session{load_state->m_session};
        if (!session)
            return;
        persistent->m_dialog_queue.push_back(
            [=]
            {
                persistent->m_dialog = std::make_unique<lgo::modal_dialog_t>(
                    engine, state->get_depth_tracker(), "清除空間全部檔案",
                    std::vector<std::string>{"空間：" + session->address,
                        "將永久刪除所有關聯服務帳戶中的全部 Drive 檔案。",
                        "包含預備與未連結的 blob；共用帳戶的其他空間檔案也可能被清除。",
                        "將取消所有使用這些服務帳戶的傳輸。",
                                             "此操作無法復原。請輸入「清除」以確認。"},
                    std::vector<std::pair<std::string, std::string>>{{"確認文字", ""}}, "清除全部");
                persistent->m_dialog_done = [=](bool accepted, const std::vector<std::string>& values)
                {
                    if (!accepted)
                        return true;
                    if (persistent->m_switching)
                    {
                        persistent->m_dialog->error("設定套用中，請稍候");
                        return false;
                    }
                    if (values.front() != "清除")
                    {
                        persistent->m_dialog->error("請輸入「清除」");
                        return false;
                    }
                    if (session != load_state->m_session)
                    {
                        persistent->m_dialog->error("空間已變更，請重新開啟清除對話框");
                        return false;
                    }
                    if (persistent->m_clear_account)
                        persistent->m_clear_account();
                    return true;
                };
            });
    };
    auto tool = [&](std::function<void()> action, std::string label)
    {
        if (compact) return toolbar_items->add_object_shared<lgo::button_classic_std_t>(
            storage_content_depth, std::move(action), std::move(label));
        return menu_right->add_object_shared<lgo::button_classic_std_t>(
            storage_content_depth, std::move(action), std::move(label));
    };
    persistent->m_paste_button = tool( [=] { trigger_paste(engine, persistent, load_state, pos, true); }, "貼上");
    persistent->m_paste_button->set_enabled(false);
    persistent->m_account_buttons.push_back(tool(
        [=]
        {
            if (load_state->m_session)
            {
                std::vector<std::shared_ptr<blob_queue_t>> gen_q, leg_q;
                load_state->m_session->snapshot_queues(gen_q, leg_q);
                for (const auto& queue : gen_q) queue->retry();
                for (const auto& queue : leg_q) queue->retry();
            }
            persistent->m_refresh();
        },
        "重新整理"));
    tool(load_state->m_settings_page, "設定");
    persistent->m_account_buttons.push_back(tool(
        std::bind(&folder_create_callback, engine, persistent, load_state, pos), "新增資料夾"));
    persistent->m_account_buttons.push_back(tool([load_state, blob_queue, pos]
        { folder_upload_callback(load_state, blob_queue, *pos); }, "上傳資料夾"));
    auto upload_file_btn = tool(
        [load_state, blob_queue, pos] { file_upload_callback(load_state, blob_queue, *pos); }, "上傳檔案");
    upload_file_btn->set_style(lgo::button_style_t::primary);
    persistent->m_account_buttons.push_back(upload_file_btn);
    auto clear_btn = tool(
        std::bind(&delete_all_callback, center_div, *progress_column, load_state), "清除");
    clear_btn->set_style(lgo::button_style_t::danger);
    persistent->m_account_buttons.push_back(clear_btn);
    if (compact && toolbar) toolbar->set_content(toolbar_items);
    auto identity = menu_right->add_object_shared<lgo::divx_soft_t>(storage_content_depth,
        lgo::size_2D{32,32},lgo::size_1D{0},
        lgo::alignment_2D{lgo::alignment_x::left,lgo::alignment_y::center});
    persistent->m_login_button = identity->add_object_ghost_shared<lgo::button_text_t<lgo::text_line_std_t>>(
        storage_content_depth,[persistent]
        { persistent->m_deferred.push_back(persistent->m_toggle_accounts); },
        "空間",lgo::std_white,lgo::size_1D{32});
    persistent->m_login_button->set_size({32,32});
    persistent->m_close_accounts = [persistent]
    {
        // state_t destruction alone does not hide its objects. Unregister
        // input handlers and GPU primitives before releasing the overlay.
        if (persistent->m_account_menu)
        {
            if (persistent->m_account_menu_key)
                persistent->m_account_menu->get_engine()->callback_key_remove(
                    std::exchange(persistent->m_account_menu_key,nullptr));
            persistent->m_account_menu->clear_state();
        }
        persistent->m_layout_accounts = {};
        persistent->m_account_menu.reset();
    };
    persistent->m_open_accounts = [engine,state,persistent](bool)
    {
        if (persistent->m_switching || persistent->m_dialog) return;
        persistent->m_close_accounts();
        const auto accounts = persistent->m_space_menu_rows ? persistent->m_space_menu_rows() :
            std::vector<GUI_persistent_t::menu_row_t>{};
        auto menu = std::make_unique<lgo::state_t>(engine,state->get_depth_tracker());
        // An independent overlay avoids toolbar clipping. Modal dialogs remain
        // in front; the full-window click area prevents clicks reaching files.
        constexpr lgo::depth_range_t content{.14f,.15f};
        auto outside = menu->add_object_shared<lgo::click_area_t>(
            lgo::depth_range_t{.159f,.159f},lgo::pos_2D{},engine->get_window_size(),
            []{},[](auto){},[](auto){},[](auto){},[persistent]
            { persistent->m_deferred.push_back(persistent->m_close_accounts); });
        const auto width = std::min<std::int64_t>(720,engine->get_window_size().x-16);
        auto panel = menu->add_object_shared<lgo::divy_soft_t>(content,lgo::pos_2D{},
            lgo::size_2D{width,0},lgo::size_1D{8},
            lgo::alignment_2D{lgo::alignment_x::left,lgo::alignment_y::top});
        auto background = menu->add_object_shared<lgo::rect_border_t>(
            lgo::pos_2D{},lgo::size_2D{width,64},lgo::theme_surface,
            lgo::size_1D{1},lgo::theme_border,lgo::depth_range_t{.1575f,.1585f});
        auto block = panel->add_object_ghost_shared<lgo::click_area_t>(
            lgo::depth_range_t{.157f,.157f},lgo::size_2D{width,0},
            []{},[](auto){},[](auto){},[](auto){},[]{});
        auto viewport = panel->add_object_shared<lgo::scroll_t>(content,
            lgo::size_2D{width-16,0},lgo::scroll_axes_t::y,lgo::size_1D{0});
        const auto row_width = viewport->view_size().x-lgo::std_margin.x;
        auto rows = std::make_shared<lgo::divy_flex_soft_t>(engine,state->get_depth_tracker(),
            content,lgo::pos_2D{},lgo::size_1D{row_width},lgo::size_1D{0},
            lgo::alignment_2D{lgo::alignment_x::left,lgo::alignment_y::top});
        auto defer = [persistent](std::function<void()> action)
        {
            persistent->m_deferred.push_back([persistent,action=std::move(action)]
            {
                persistent->m_close_accounts();
                try { if (action) action(); }
                catch (const std::exception& error) { persistent->m_directory_status->set_text(error.what()); }
            });
        };
        // Phones list each row's actions on a second line under its name.
        const bool compact{engine->get_window_size().x < storage_compact_width};
        for (const auto& account : accounts)
        {
            auto row = rows->add_object_shared<lgo::divx_soft_t>(content,
                lgo::size_2D{row_width,48},lgo::size_1D{8},
                lgo::alignment_2D{lgo::alignment_x::left,lgo::alignment_y::center});
            if (account.photo)
            {
                auto photo = row->add_object_shared<profile_image_t>(content,lgo::size_2D{32,32});
                photo->picture(account.portrait);
                row->add_object<lgo::std_liney_t>(content,lgo::size_1D{32},lgo::std_dark_gray);
            }
            const auto photo_width = account.photo ? 32+lgo::std_line_size.x+2*8 : 0;
            const auto actions_width = compact ? 0 :
                static_cast<std::int64_t>(account.actions.size())*(32+lgo::std_line_size.x+16);
            row->add_object<lgo::text_line_scroll_std_t>(content,account.text,lgo::std_white,
                lgo::size_1D{std::max<std::int64_t>(32,row_width-actions_width-photo_width-8)},false);
            auto action_row = compact && !account.actions.empty() ? rows->add_object_shared<lgo::divx_soft_t>(content,
                lgo::size_2D{row_width,40},lgo::size_1D{8},
                lgo::alignment_2D{lgo::alignment_x::left,lgo::alignment_y::center}) : row;
            for (const auto& [label,action] : account.actions)
            {
                action_row->add_object<lgo::std_liney_t>(content,lgo::size_1D{32},lgo::std_dark_gray);
                auto button = action_row->add_object_shared<progress_button_t>(content,[defer,action] { defer(action); },
                    label,lgo::std_blue_light,lgo::size_1D{32});
                button->set_tooltip(lgo::button_tooltip_t::shared(engine)->describe(label)+"\n"+account.text);
                if (!action) button->set_enabled(false, persistent->m_space_menu_disabled_reason
                    ? persistent->m_space_menu_disabled_reason(label) : "目前無法使用");
            }
        }
        // Include the soft div's gaps between rows in the viewport height.
        // Counting only row heights adds a scrollbar even when all rows fit.
        const auto list_height = rows->get_size().y;
        // Soft div margins separate siblings; inset the first email explicitly.
        viewport->set_content(std::move(rows),lgo::pos_2D{lgo::std_margin.x,0});
        auto footer = panel->add_object_shared<lgo::divx_soft_t>(content,
            lgo::size_2D{width-16,32},lgo::size_1D{8},
            lgo::alignment_2D{lgo::alignment_x::right,lgo::alignment_y::center});
        if (persistent->m_space_menu_actions)
            for (const auto& [label,action] : persistent->m_space_menu_actions())
            {
                auto button=footer->add_object_shared<lgo::button_classic_std_t>(content,[defer,action] { defer(action); },label);
                button->set_enabled(bool(action),persistent->m_space_menu_disabled_reason ?
                    persistent->m_space_menu_disabled_reason(label) : "目前沒有可用操作");
            }
        persistent->m_layout_accounts = [engine,persistent,panel,background,block,outside,viewport,list_height]
        {
            const auto window = engine->get_window_size();
            const auto anchor = persistent->m_login_button->get_pos();
            const auto height = std::min(list_height,std::max<std::int64_t>(0,window.y-anchor.y-112));
            viewport->set_size({viewport->get_size().x,height});
            panel->set_size({panel->get_size().x,height+64});
            panel->set_pos({std::clamp<std::int64_t>(anchor.x+32-panel->get_size().x,8,
                std::max<std::int64_t>(8,window.x-panel->get_size().x-8)),anchor.y+40});
            background->set_pos(panel->get_pos());
            block->set_pos(panel->get_pos());
            background->set_size(panel->get_size());
            block->set_size(panel->get_size());
            outside->set_size(window);
        };
        persistent->m_account_menu = std::move(menu);
        persistent->m_account_menu_key = engine->callback_key_add([persistent](int key,int action,int)
        {
            if (key==GLFW_KEY_ESCAPE && action==GLFW_PRESS)
                persistent->m_deferred.push_back(persistent->m_close_accounts);
        });
        persistent->m_layout_accounts();
    };
    persistent->m_toggle_accounts = [persistent]
    {
        if (persistent->m_account_menu) persistent->m_close_accounts();
        else persistent->m_open_accounts(false);
    };
    persistent->m_account_status = [login=std::weak_ptr{persistent->m_login_button}](bool)
    {
        if (auto button = login.lock())
        {
            button->set_text("空間");
            button->show();
        }
    };
    persistent->m_account_status(bool(load_state->m_session));
    if (compact)
    {
        // The width is fixed (portrait); the soft keyboard changes the height.
        engine->callback_window_resize_set(
            [main = std::weak_ptr{main_div}, left = std::weak_ptr{menu_left}, right = std::weak_ptr{menu_right},
             bar = std::weak_ptr{toolbar}, header = std::weak_ptr{header_line}, work = std::weak_ptr{work_div},
             browser = std::weak_ptr{browser_div}, viewer = std::weak_ptr{viewer_div}, nav = std::weak_ptr{navigation},
             layout_navigation, headings = std::weak_ptr{directory_header}, line = std::weak_ptr{bottom_line},
             bottom = std::weak_ptr{bottom_div}, progress = std::weak_ptr{*progress_column},
             row = std::weak_ptr{state_row}, center = std::weak_ptr{center_div}, persistent, bottom_height,
             leading, toolbar_height](lgo::size_2D size)
            {
                auto main_div{main.lock()}; auto menu_left{left.lock()}; auto menu_right{right.lock()};
                auto toolbar{bar.lock()}; auto header_line{header.lock()}; auto work_div{work.lock()};
                auto browser_div{browser.lock()}; auto viewer_div{viewer.lock()}; auto navigation{nav.lock()};
                auto directory_header{headings.lock()}; auto bottom_line{line.lock()}; auto bottom_div{bottom.lock()};
                auto progress_column{progress.lock()}; auto state_row{row.lock()}; auto center_div{center.lock()};
                if (!main_div || !menu_left || !menu_right || !toolbar || !header_line || !work_div || !browser_div ||
                    !viewer_div || !navigation || !directory_header || !bottom_line || !bottom_div ||
                    !progress_column || !state_row || !center_div)
                    return;
                main_div->set_size(size);
                const auto width{main_div->space_x(lgo::std_margin).x};
                menu_left->set_size({width, menu_left->get_size().y});
                menu_right->set_size({width, menu_right->get_size().y});
                toolbar->set_size({width, toolbar_height});
                persistent->m_directory_status->set_size({width, persistent->m_directory_status->get_size().y});
                header_line->set_size({width, header_line->get_size().y});
                const auto bottom_size{bottom_height(size.y)};
                work_div->set_size({width, std::max<std::int64_t>(0, size.y - work_div->get_pos().y - bottom_size -
                    lgo::std_line_size.x - 3 * lgo::std_margin.x)});
                auto browser_size{work_div->space_2D(lgo::std_margin)};
                browser_size.x += browser_div->get_size().x + lgo::std_margin.x;
                browser_div->set_size(browser_size);
                navigation->set_size({browser_div->space_x(lgo::std_margin).x, leading + 8});
                layout_navigation();
                auto viewer_size{browser_div->space_2D(lgo::std_margin)};
                viewer_size.y += viewer_div->get_size().y + lgo::std_margin.x;
                viewer_div->set_size(viewer_size);
                directory_header->set_size({viewer_div->view_size().x, directory_header->get_size().y});
                auto contents{std::static_pointer_cast<lgo::divy_flex_soft_t>(viewer_div->content())};
                contents->set_size({viewer_div->view_size().x, contents->get_size().y});
                contents->fit_children_sideways();
                contents->visit_children([](lgo::GUI_object_t& child)
                    { if (auto entry{dynamic_cast<lgo::divy_flex_soft_t*>(&child)}) entry->fit_children_sideways(); });
                bottom_line->set_size({width, bottom_line->get_size().y});
                bottom_div->set_size({width, bottom_size});
                progress_column->set_size({bottom_div->space_x(lgo::std_margin).x,
                    bottom_size - leading - 2 * lgo::std_margin.x});
                state_row->set_size({bottom_div->space_x(lgo::std_margin).x, state_row->get_size().y});
                center_div->set_size(size);
                if (persistent->m_account_menu) persistent->m_layout_accounts();
            });
        list(engine, persistent, multi, load_state, blob_queue, viewer_div, pos);
        return;
    }
    // Weak references keep the engine callback from retaining an obsolete UI after clear_state().
    engine->callback_window_resize_set(
        [main = std::weak_ptr{main_div}, left = std::weak_ptr{menu_left}, right = std::weak_ptr{menu_right},
         header = std::weak_ptr{header_line}, work = std::weak_ptr{work_div},
         status = std::weak_ptr{state_div}, left_col = std::weak_ptr{left_column},
         progress = std::weak_ptr{*progress_column},
         separator = std::weak_ptr{column_line}, browser = std::weak_ptr{browser_div}, viewer = std::weak_ptr{viewer_div},
         nav = std::weak_ptr{navigation}, layout_navigation,
         headings = std::weak_ptr{directory_header},
         srow = std::weak_ptr{search_row}, sbox = std::weak_ptr{search_box}, sframe = std::weak_ptr{search_frame},
         tline = std::weak_ptr{telemetry_line}, ttext = std::weak_ptr{persistent->m_telemetry_text},
         center = std::weak_ptr{center_div}, persistent](lgo::size_2D size)
        {
            auto main_div{main.lock()};
            auto menu_left{left.lock()};
            auto menu_right{right.lock()};
            auto header_line{header.lock()};
            auto work_div{work.lock()};
            auto state_div{status.lock()};
            auto left_column{left_col.lock()};
            auto progress_column{progress.lock()};
            auto column_line{separator.lock()};
            auto viewer_div{viewer.lock()};
            auto browser_div{browser.lock()};
            auto directory_header{headings.lock()};
            auto search_row{srow.lock()};
            auto search_box{sbox.lock()};
            auto search_frame{sframe.lock()};
            auto telemetry_line{tline.lock()};
            auto telemetry_text{ttext.lock()};
            auto center_div{center.lock()};
            if (!main_div || !menu_left || !menu_right || !header_line || !work_div || !left_column ||
                !state_div || !progress_column || !column_line || !browser_div || !viewer_div ||
                !directory_header || !center_div)
            {
                return;
            }
            main_div->set_size(size);
            menu_left->set_size(lgo::size_2D{main_div->space_x(lgo::std_margin).x, menu_left->get_size().y});
            // All seven toolbar actions still fit at the 800-pixel minimum.
            if (size.x < 1000) menu_left->hide();
            else menu_left->show();
            menu_right->set_size(
                lgo::size_2D{main_div->space_x(lgo::std_margin).x, menu_right->get_size().y});
            // Preserve toolbar actions while letting longer status text scroll horizontally.
            persistent->m_directory_status->set_size({std::clamp<std::int64_t>(
                menu_right->get_size().x - 40 - 7 * (lgo::button_classic_std_impl_t::size.x + lgo::std_margin.x),
                0, 320), persistent->m_directory_status->get_size().y});
            header_line->set_size(
                lgo::size_2D{main_div->space_x(lgo::std_margin).x, header_line->get_size().y});
            if (telemetry_line)
                telemetry_line->set_size(lgo::size_2D{main_div->space_x(lgo::std_margin).x, telemetry_line->get_size().y});
            if (telemetry_text)
                telemetry_text->set_size(lgo::size_2D{main_div->space_x(lgo::std_margin).x, telemetry_text->get_size().y});
            // space_2D() reserves a gap for another child. Compute remaining height for work_div
            // while accounting for the telemetry strip positioned beneath it.
            auto work_size{main_div->space_2D(lgo::std_margin)};
            work_size.y += work_div->get_size().y + lgo::std_margin.x;
            work_div->set_size({work_size.x, std::max<std::int64_t>(0, work_size.y)});
            persistent->layout_diagnostics(work_div->get_pos(), work_div->get_size());
            const auto height{work_div->space_y(lgo::std_margin).x};
            left_column->set_size(lgo::size_2D{left_column->get_size().x, height});
            const auto prog_height{std::max<std::int64_t>(
                0, height - state_div->get_size().y - lgo::std_line_size.x - 4 * lgo::std_margin.x)};
            progress_column->set_size(lgo::size_2D{progress_column->get_size().x, prog_height});
            column_line->set_size(lgo::size_2D{column_line->get_size().x, height});
            auto browser_size{work_div->space_2D(lgo::std_margin)};
            browser_size.x += browser_div->get_size().x + lgo::std_margin.x;
            browser_div->set_size(browser_size);
            if (auto navigation = nav.lock())
            {
                navigation->set_size({browser_div->space_x(lgo::std_margin).x,
                    lgo::font_preference_t::default_get()[0]->leading_get() + 8});
                layout_navigation();
            }
            if (search_row && search_box && search_frame)
            {
                const auto sr_w{browser_div->space_x(lgo::std_margin).x};
                search_row->set_size({sr_w, search_row->get_size().y});
                const auto si_w{std::max<std::int64_t>(
                    120, sr_w - lgo::button_classic_std_impl_t::size.x - lgo::std_margin.x)};
                search_box->set_size({si_w, search_row->get_size().y});
                search_frame->set_pos(search_box->get_pos());
                search_frame->set_size({si_w, search_row->get_size().y});
                if (persistent->m_search_input)
                    persistent->m_search_input->set_size({si_w, persistent->m_search_input->get_size().y});
            }
            auto viewer_size{browser_div->space_2D(lgo::std_margin)};
            viewer_size.y += viewer_div->get_size().y + lgo::std_margin.x;
            viewer_div->set_size(viewer_size);
            directory_header->set_size({viewer_div->view_size().x, directory_header->get_size().y});
            auto contents{std::static_pointer_cast<lgo::divy_flex_soft_t>(viewer_div->content())};
            contents->set_size({viewer_div->view_size().x,contents->get_size().y});
            contents->fit_children_sideways();
            // Resizing the horizontal child recomputes all three entry columns.
            contents->visit_children([](lgo::GUI_object_t& child)
                { if (auto row{dynamic_cast<lgo::divy_flex_soft_t*>(&child)}) row->fit_children_sideways(); });

            center_div->set_size(size);
            // Win32's modal sizing loop repaints without returning to the app's
            // message_loop(). Move the popup in the same resize as its toolbar.
            if (persistent->m_account_menu) persistent->m_layout_accounts();
        });
    engine->callback_drop_set([persistent, load_state, pos](std::vector<std::string> dropped)
    {
        persistent->m_deferred.push_back([persistent, load_state, pos, dropped = std::move(dropped)]
        {
            if (persistent->m_dialog || persistent->m_switching) return;
            auto session{load_state->m_session};
            if (!session || session->clearing)
            {
                if (persistent->m_directory_status) persistent->m_directory_status->set_text("請先開啟可用空間");
                return;
            }
            if (persistent->m_breadcrumb_folder.empty() || persistent->m_breadcrumb_folder != *pos ||
                persistent->m_cached_session != session)
            {
                if (persistent->m_directory_status) persistent->m_directory_status->set_text("目錄切換中，請稍候");
                return;
            }
            const auto plan{plan_upload_drop(dropped)};
            if (plan.accepted_paths.empty())
            {
                if (persistent->m_directory_status) persistent->m_directory_status->set_text("無可上傳項目");
                return;
            }
            begin_upload_batch(load_state, std::move(session), plan.accepted_paths, *pos);
            const auto skipped{plan.skipped_nonexistent + plan.skipped_symlinks +
                               plan.skipped_unsupported + plan.skipped_duplicates};
            if (persistent->m_directory_status)
                persistent->m_directory_status->set_text(
                    skipped ? std::format("已加入 {} 項（略過 {}）", plan.accepted_paths.size(), skipped)
                            : std::format("已加入 {} 項上傳", plan.accepted_paths.size()));
        });
    });
    persistent->m_shortcut_key = engine->callback_key_add(
        [engine, state, persistent, multi, load_state, blob_queue, pos,
         viewer = std::weak_ptr{viewer_div}](int key, int action, int mods)
        {
            if (action != GLFW_PRESS && action != GLFW_REPEAT) return;
            const shortcut_keycodes_t keys{
                GLFW_KEY_ESCAPE, GLFW_KEY_F5, GLFW_KEY_F, GLFW_KEY_U, GLFW_KEY_V,
                GLFW_KEY_DELETE, GLFW_KEY_BACKSPACE, GLFW_KEY_UP, GLFW_KEY_DOWN,
                GLFW_KEY_ENTER, GLFW_KEY_KP_ENTER};
            const auto* focus{state->get_focus()};
            const shortcut_context_t ctx{
                .modal_open = static_cast<bool>(persistent->m_dialog),
                .account_menu_open = static_cast<bool>(persistent->m_account_menu),
                .diagnostics_open = persistent->m_diagnostics_visible,
                .text_input_focused = focus && focus->active(),
                .ctrl = (mods & GLFW_MOD_CONTROL) != 0,
                .shift = (mods & GLFW_MOD_SHIFT) != 0,
                .is_repeat = (action == GLFW_REPEAT),
                .key = key};
            const auto act{dispatch_shortcut(ctx, keys)};
            if (act == shortcut_action_t::none) return;
            persistent->m_deferred.push_back([=]
            {
                switch (act)
                {
                case shortcut_action_t::close_modal_or_menu:
                    if (persistent->m_dialog)
                        persistent->m_dialog->cancel();
                    else if (persistent->m_account_menu && persistent->m_close_accounts)
                        persistent->m_close_accounts();
                    else if (persistent->m_diagnostics_visible)
                        persistent->show_diagnostics(false);
                    else if (state->get_focus() && state->get_focus()->active())
                        state->get_focus()->clear();
                    break;
                case shortcut_action_t::refresh:
                    if (persistent->m_refresh) persistent->m_refresh();
                    break;
                case shortcut_action_t::focus_search:
                    if (persistent->m_search_input) persistent->m_search_input->focus();
                    break;
                case shortcut_action_t::upload_prompt:
                    if (!persistent->m_switching && load_state->m_session && !load_state->m_session->clearing)
                        file_upload_callback(load_state, blob_queue, *pos);
                    break;
                case shortcut_action_t::new_folder_prompt:
                    if (!persistent->m_switching && load_state->m_session && !load_state->m_session->clearing)
                        folder_create_callback(engine, persistent, load_state, pos);
                    break;
                case shortcut_action_t::paste_items:
                    trigger_paste(engine, persistent, load_state, pos, false);
                    break;
                case shortcut_action_t::delete_selected:
                    if (!persistent->m_selected_index || *persistent->m_selected_index >= persistent->m_visible_entries.size())
                        break;
                    if (persistent->m_cached_session == load_state->m_session && load_state->m_session &&
                        !load_state->m_session->clearing)
                    {
                        const auto src_idx{persistent->m_visible_entries[*persistent->m_selected_index].source_index};
                        if (src_idx < persistent->m_cached_entries_json.size())
                            delete_dialog(engine, persistent, load_state, persistent->m_cached_session,
                                          persistent->m_cached_source, persistent->m_cached_entries_json[src_idx]);
                    }
                    break;
                case shortcut_action_t::navigate_back:
                    if (!persistent->m_breadcrumb_ancestors.empty() && !persistent->m_switching &&
                        load_state->m_session && !load_state->m_session->clearing)
                    {
                        if (auto target{viewer.lock()})
                            folder_button_callback(engine, persistent, multi, load_state, blob_queue,
                                                   target, pos, persistent->m_breadcrumb_ancestors.back());
                    }
                    break;
                case shortcut_action_t::move_selection_up:
                {
                    if (persistent->m_visible_entries.empty()) break;
                    std::size_t next{0};
                    if (persistent->m_selected_index)
                        next = *persistent->m_selected_index > 0 ? (*persistent->m_selected_index - 1) : 0;
                    apply_directory_selection(persistent, next);
                    break;
                }
                case shortcut_action_t::move_selection_down:
                {
                    if (persistent->m_visible_entries.empty()) break;
                    std::size_t next{0};
                    if (persistent->m_selected_index)
                        next = std::min(*persistent->m_selected_index + 1, persistent->m_visible_entries.size() - 1);
                    apply_directory_selection(persistent, next);
                    break;
                }
                case shortcut_action_t::activate_selected:
                    if (!persistent->m_selected_index || *persistent->m_selected_index >= persistent->m_visible_entries.size())
                        break;
                    if (load_state->m_session && !load_state->m_session->clearing && !persistent->m_switching)
                    {
                        const auto& item{persistent->m_visible_entries[*persistent->m_selected_index]};
                        if (item.type == "folder")
                        {
                            if (auto target{viewer.lock()})
                                folder_button_callback(engine, persistent, multi, load_state, blob_queue,
                                                       target, pos, item.id);
                        }
                        else
                        {
                            file_download_callback(load_state, item.name, item.id);
                        }
                    }
                    break;
                default:
                    break;
                }
            });
        });
    // Below this size the fixed-width desktop controls and status column would overlap.
    glfwSetWindowSizeLimits(engine->window_get(), 800, 600, GLFW_DONT_CARE, GLFW_DONT_CARE);
    list(engine, persistent, multi, load_state, blob_queue, viewer_div, pos);
    return;
}

auto GUI_persistent_t::layout_diagnostics(lgo::pos_2D pos, lgo::size_2D size) -> void
{
    m_diagnostics_backdrop->set_pos(pos);
    m_diagnostics_backdrop->set_size(size);
    constexpr std::int64_t gap{16};
    const auto columns{std::max<std::int64_t>(1, (size.x - gap) / 360)};
    const auto width{(size.x - gap) / columns - gap};
    const auto row_height{m_load_easy_status.front()->get_size().y + 8};
    const auto rows_available{std::max<std::int64_t>(1, (size.y - 112) / row_height)};
    const auto rows_needed{(static_cast<std::int64_t>(load_easy_count) + columns - 1) / columns};
    const auto rows{std::min(rows_available, rows_needed)};
    m_diagnostics_summary->set_pos({pos.x + gap, pos.y + gap});
    m_diagnostics_summary->set_size({size.x - 2 * gap, m_diagnostics_summary->get_size().y});
    m_diagnostics_page_size = std::min<std::size_t>(m_load_easy_status.size(),columns * rows);
    m_diagnostics_page = std::min(m_diagnostics_page, (std::max(std::size_t{1},m_easy_status.size()) - 1) / m_diagnostics_page_size);
    for (std::size_t i{}; i < m_load_easy_status.size(); ++i)
    {
        auto& label{m_load_easy_status[i]};
        const auto slot{i % m_diagnostics_page_size};
        label->set_pos({pos.x + gap + static_cast<std::int64_t>(slot / rows) * (width + gap),
                        pos.y + 64 + static_cast<std::int64_t>(slot % rows) * row_height});
        label->set_size({width, label->get_size().y});
    }
    const auto footer_y{pos.y + size.y - 40};
    m_diagnostics_previous->set_pos({pos.x + gap, footer_y});
    m_diagnostics_next->set_pos({pos.x + gap + 112, footer_y});
    m_diagnostics_page_text->set_pos({pos.x + gap + 240, footer_y});
    show_diagnostics(m_diagnostics_visible);
}

auto GUI_persistent_t::show_diagnostics(bool show) -> void
{
    m_diagnostics_visible = show;
    const auto total = std::max(std::size_t{1},m_easy_status.size());
    const auto pages{(total + m_diagnostics_page_size - 1) / m_diagnostics_page_size};
    m_diagnostics_page_text->set_text(std::format("F3 連線狀態  {}/{}", m_diagnostics_page + 1, pages), false);
    m_diagnostics_summary->set_text(m_frame_rate->get_text() + "  |  " +
        m_blob_queue_cycle_rate->get_text() + "  |  " + m_blob_queue_count->get_text() +
        std::format("  |  worker: {}/{}",m_easy_status.size()-m_easy_idle.size(),m_worker_limit), false);
    for (auto& object : std::vector<std::shared_ptr<lgo::GUI_object_t>>{
             m_diagnostics_backdrop, m_diagnostics_summary, m_diagnostics_page_text,
             m_diagnostics_previous, m_diagnostics_next})
        if (show)
            object->show();
        else
            object->hide();
    for (std::size_t i{}; i < m_load_easy_status.size(); ++i)
        if (show && i < m_diagnostics_page_size && m_diagnostics_page*m_diagnostics_page_size+i<total)
            m_load_easy_status[i]->show();
        else
            m_load_easy_status[i]->hide();
}

GUI_persistent_t::~GUI_persistent_t()
{
    if(m_listing_builder)*m_listing_builder={};
    for (auto& listing : m_listings)
        listing.control->cancel();
    m_dialog_done = {};
    m_dialog.reset();
    if (m_close_accounts) m_close_accounts();
    if (m_engine)
    {
        if (m_shortcut_key)
            m_engine->callback_key_remove(std::exchange(m_shortcut_key, nullptr));
        m_engine->callback_drop_set({});
    }
}

auto GUI_persistent_t::set_directory_header_font(const std::string& path) -> void
{
    // Glyph caches retain face pointers. Keep prior 12px faces alive through
    // settings changes, just as storage.cpp retains the normal-size faces.
    if(!m_directory_header_paths.contains(path))
    {
        m_directory_header_paths[path]=m_directory_header_faces.size();
        m_directory_header_faces.push_back(std::make_unique<lgo::font_face_t>(path,12));
    }
    m_directory_header_font.assign(1,m_directory_header_faces.at(m_directory_header_paths.at(path)).get());
}
