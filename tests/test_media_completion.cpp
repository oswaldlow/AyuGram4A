// Exercises the production controller, file codec and real CPU worker without sockets.
#include "tg3ds/app/controller.hpp"
#include "tg3ds/ui/media_cpu.hpp"
#include "tg3ds/ui/visual_fixture.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include <algorithm>
#include <atomic>
#include <fcntl.h>
#include <sys/stat.h>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <zlib.h>
#include <unistd.h>
using namespace tg3ds;
namespace {
std::vector<std::uint8_t> read(const std::string& path) {
    std::ifstream file(path,std::ios::binary);assert(file);
    return {std::istreambuf_iterator<char>(file),std::istreambuf_iterator<char>()};
}
void write(const std::string& path,const std::vector<std::uint8_t>& bytes) {
    std::ofstream f(path,std::ios::binary);assert(f);f.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());assert(f);
}
std::vector<std::uint8_t> tgs() {
    auto input=read("vendor/thorvg/test/resources/test9.lot");z_stream z{};
    assert(deflateInit2(&z,Z_DEFAULT_COMPRESSION,Z_DEFLATED,MAX_WBITS+16,8,Z_DEFAULT_STRATEGY)==Z_OK);
    std::vector<std::uint8_t> result(compressBound(input.size())+32);
    z.next_in=input.data();z.avail_in=input.size();z.next_out=result.data();z.avail_out=result.size();
    assert(deflate(&z,Z_FINISH)==Z_STREAM_END);result.resize(z.total_out);assert(deflateEnd(&z)==Z_OK);return result;
}
// Queue capacity includes unread results, so fullness is deterministic even
// when the real worker finishes quickly. No decoder/runtime mocking is needed.
struct BusyQueue {
    std::vector<std::uint64_t> tokens;
    explicit BusyQueue(bool saturate=true) {
        for(int i=0;i<3;++i) {ui::MediaCpuJob j;j.kind=ui::MediaCpuKind::DecodeMemory;j.bytes={0};auto t=ui::submit_media_cpu_job(j);assert(t);tokens.push_back(t);}
        if(saturate) {ui::MediaCpuJob j;j.kind=ui::MediaCpuKind::ValidateImageMemory;j.bytes={0};auto t=ui::submit_media_cpu_job(j);assert(t);tokens.push_back(t);}
        ui::MediaCpuJob j;j.bytes={0};assert(!ui::submit_media_cpu_job(j));
    }
    void release_one(){assert(!tokens.empty());ui::cancel_media_cpu_job_and_wait(tokens.back());tokens.pop_back();}
    ~BusyQueue(){for(auto t:tokens)ui::cancel_media_cpu_job_and_wait(t);}
};
}
namespace tg3ds::app {
struct AppControllerTestAccess {
    using Kind=AppController::MediaRequestKind;
    using Pending=AppController::PendingMedia;
    static void seed(AppController& c) {
        c.session_.user_id=1;c.session_.api_id=1;c.histories_.assign(1,{});c.history_loaded_={true};c.history_complete_={false};
        c.unread_counts_={0};c.dialog_previews_.resize(1);c.read_inbox_max_ids_={0};c.server_read_inbox_max_ids_={0};
        c.read_outbox_max_ids_={0};c.read_report_due_us_={0};c.model_.status="Chats ready";c.model_.detail="Current conversation";
        c.enable_background_work();
    }
    static Pending pending(AppController& c,Kind kind,std::size_t size,bool custom=false) {
        Pending p;p.active=true;p.message_id=91;p.peer.kind=mtproto::ApiPeerKind::Self;p.kind=kind;
        p.media.id=73001;p.media.access_hash=84;p.media.dc_id=2;p.media.size=size;p.media.file_reference={8,4,2};
        p.media.kind=kind==Kind::Photo?mtproto::ApiMediaKind::Photo:kind==Kind::Voice?mtproto::ApiMediaKind::Voice:
            kind==Kind::Document?mtproto::ApiMediaKind::File:mtproto::ApiMediaKind::Sticker;
        p.media.mime_type=kind==Kind::Sticker?"application/x-tgsticker":kind==Kind::Photo?"image/jpeg":kind==Kind::Voice?"audio/ogg":"application/octet-stream";
        p.path=c.state_path_+(kind==Kind::Sticker?".media-sticker-73001.bin":".file.bin");
        if(custom){p.custom_emoji_document_id=p.media.id;p.silent=true;c.custom_emoji_documents_={p.media};}
        else {c.requested_media_.active=true;c.requested_media_.message_id=p.message_id;c.requested_media_.peer=p.peer;c.requested_media_.kind=p.kind;}
        return p;
    }
    static mtproto::ConnectionEvent event(const std::vector<std::uint8_t>& bytes) {
        mtproto::TlWriter w;w.put_u32(0x096a18d5U);w.put_u32(0xaa963b05U);w.put_i32(0);w.put_bytes(bytes);
        mtproto::ConnectionEvent e;e.type=mtproto::ConnectionEventType::RpcResult;e.body=w.take();return e;
    }
    static void drain(AppController& c) {
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(c.media_completion_.active){c.pump_media_completion();assert(std::chrono::steady_clock::now()<end);std::this_thread::yield();}
        assert(!c.pending_media_.active&&!c.media_resume_stage_);
    }
    static void await_stage(AppController& c,unsigned stage) {
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(c.media_completion_.active&&c.media_completion_.stage!=stage) {
            c.pump_media_completion();assert(std::chrono::steady_clock::now()<end);std::this_thread::yield();
        }
        assert(c.media_completion_.active&&c.media_completion_.stage==stage);
    }
    static void full_file(const std::string& path,Kind kind,const std::vector<std::uint8_t>& bytes,bool custom=false) {
        AppController c(path+".session",path);seed(c);auto p=pending(c,kind,bytes.size(),custom);
        p.offset=std::min<std::size_t>(16,bytes.size()/2);assert(p.offset>0);
        write(p.path+".part",{bytes.begin(),bytes.begin()+p.offset});
        c.pending_media_=p;c.finish_media_result(event({bytes.begin()+p.offset,bytes.end()}));
        assert(c.media_completion_.active&&c.media_completion_.stage==1&&!c.media_completion_.token);
        assert(read(p.path+".part").size()==std::size_t(p.offset)); // Caller did not append synchronously.
        assert(!std::filesystem::exists(p.path));
        if(kind!=Kind::Document) {
            await_stage(c,2);assert(read(p.path+".part")==bytes); // Exactly one tail, before validation.
            assert(!std::filesystem::exists(p.path));
        }
        drain(c);assert(read(p.path)==bytes&&!std::filesystem::exists(p.path+".part"));
        for(int i=0;i<100;++i)c.pump_media_completion();assert(read(p.path)==bytes);
        if(custom) {
            assert(c.model_.status=="Chats ready"&&c.model_.detail=="Current conversation");
            assert(c.custom_emoji_animation_unavailable_ids_.empty()&&c.custom_emoji_revision_==1);
            assert(c.model_.custom_emoji_documents.size()==1);
            assert(c.model_.custom_emoji_documents.front().media.transfer_state==MediaTransferState::Ready);
        } else {
            assert(!c.requested_media_.active&&c.media_failures_.empty());
            assert(c.model_.status==(kind==Kind::Photo?"Photo ready":kind==Kind::Voice?"Voice ready":kind==Kind::Document?"File ready":"Sticker ready"));
        }
        std::cout<<"PASS async resume/promote kind="<<int(kind)<<" custom="<<custom<<" bytes="<<bytes.size()<<" exactly once\n";
    }
    static void queue_busy(const std::string& path,const std::vector<std::uint8_t>& image) {
        AppController c(path+".session",path);seed(c);auto p=pending(c,Kind::Photo,image.size());BusyQueue full;
        c.pending_media_=p;c.finish_media_result(event(image));
        for(int i=0;i<100;++i)c.pump_media_completion();
        assert(c.media_completion_.active&&!c.media_completion_.token&&c.media_completion_.job.bytes==image);
        assert(c.pending_media_.active&&c.requested_media_.active&&!std::filesystem::exists(p.path+".part"));
        full.release_one();await_stage(c,2);assert(read(p.path+".part")==image);
        // Fill the slot just released by AppendFile; validation must also retry.
        ui::MediaCpuJob j;j.kind=ui::MediaCpuKind::ValidateImageMemory;j.bytes={0};auto token=ui::submit_media_cpu_job(j);assert(token);full.tokens.push_back(token);
        for(int i=0;i<100;++i)c.pump_media_completion();
        assert(c.media_completion_.active&&c.media_completion_.stage==2&&!c.media_completion_.token);
        assert(!std::filesystem::exists(p.path)&&read(p.path+".part")==image);
        full.release_one();drain(c);assert(read(p.path)==image);
        std::cout<<"PASS queue busy: append and validation retry with no dropped bytes or duplicate append\n";
    }
    static void presentation_reserve(const std::string& path,const std::vector<std::uint8_t>& image) {
        AppController c(path+".session",path);seed(c);auto p=pending(c,Kind::Photo,image.size());BusyQueue presentation(false);
        c.pending_media_=p;c.finish_media_result(event(image));drain(c);assert(read(p.path)==image);
        assert(presentation.tokens.size()==3);
        std::cout<<"PASS three unread presentation jobs cannot starve controller append/validation\n";
    }
    static void invalid(const std::string& path,Kind kind,bool custom) {
        AppController c(path+".session",path);seed(c);const std::vector<std::uint8_t> bad={'n','o','t','m','e','d','i','a'};
        auto p=pending(c,kind,bad.size(),custom);c.pending_media_=p;c.finish_media_result(event(bad));
        await_stage(c,2);assert(read(p.path+".part")==bad);drain(c);
        assert(!std::filesystem::exists(p.path)&&!std::filesystem::exists(p.path+".part"));
        if(custom)assert(c.custom_emoji_animation_unavailable_ids_==std::vector<std::int64_t>({p.media.id})&&c.model_.status=="Chats ready");
        else assert(!c.requested_media_.active&&!c.media_failures_.empty());
        std::cout<<"PASS invalid media kind="<<int(kind)<<" custom="<<custom<<" never promoted\n";
    }
    static void stale(const std::string& path,const std::vector<std::uint8_t>& image,int scope) {
        AppController c(path+".session",path);seed(c);auto p=pending(c,Kind::Photo,image.size());
        c.pending_media_=p;c.finish_media_result(event(image));await_stage(c,2);
        // Submit, but leave ownership/publication to the controller; the result
        // may already be ready when its original scope becomes stale.
        c.media_completion_.token=ui::submit_media_cpu_job(c.media_completion_.job);assert(c.media_completion_.token);
        // A same-priority later token is a worker fence: completion is Ready
        // before switching scope, not just cancelled while still queued.
        ui::MediaCpuJob fence;fence.kind=ui::MediaCpuKind::ValidateImageMemory;fence.bytes={0};
        const auto fence_token=ui::submit_media_cpu_job(fence);assert(fence_token);ui::MediaCpuResult ignored;
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!ui::take_media_cpu_result(fence_token,ignored)){assert(std::chrono::steady_clock::now()<end);std::this_thread::yield();}
        if(scope==0)++c.session_.user_id;else if(scope==1)++c.connection_generation_;else c.reset_media_transport(true);
        c.pump_media_completion();assert(!c.media_completion_.active&&!c.media_resume_stage_);
        assert(!std::filesystem::exists(p.path)&&read(p.path+".part")==image);
        c.reset_media_transport(true);assert(!c.pending_media_.active);
        std::filesystem::remove(p.path+".part");
        for(int i=0;i<100;++i)c.pump_media_completion();assert(!std::filesystem::exists(p.path));
        std::cout<<"PASS stale completion scope="<<scope<<" discarded before promotion\n";
    }
    static void append_cancellation_barrier(const std::string& path) {
        AppController c(path+".session",path);seed(c);
        const std::vector<std::uint8_t> bytes(1024U*1024U,0x5a);auto p=pending(c,Kind::Document,bytes.size());
        // A FIFO provides real, deterministic slow I/O without altering the
        // worker. Its pipe buffer is far smaller than this one-MiB append.
        const auto fifo=p.path+".part";assert(mkfifo(fifo.c_str(),0600)==0);
        const int reader=open(fifo.c_str(),O_RDONLY|O_NONBLOCK);assert(reader>=0);
        c.pending_media_=p;c.finish_media_result(event(bytes));
        c.media_completion_.token=ui::submit_media_cpu_job(c.media_completion_.job);assert(c.media_completion_.token);
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        std::uint8_t first=0;
        while(::read(reader,&first,1)!=1){assert(std::chrono::steady_clock::now()<end);std::this_thread::yield();}
        assert(first==0x5a); // Worker is inside fwrite, not merely queued.
        std::atomic<bool> entered{false},joined{false};
        std::thread cancellation([&]{entered=true;c.reset_media_transport(true);joined=true;});
        while(!entered)std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));assert(!joined);
        std::size_t received=1;std::uint8_t chunk[8192];
        while(received<bytes.size()) {
            const auto n=::read(reader,chunk,sizeof(chunk));
            if(n>0){assert(std::all_of(chunk,chunk+n,[](auto b){return b==0x5a;}));received+=n;}
            else std::this_thread::yield();
            assert(std::chrono::steady_clock::now()<end);
        }
        cancellation.join();close(reader);assert(joined&&!c.media_completion_.active&&!c.pending_media_.active);
        assert(!std::filesystem::exists(p.path));assert(std::filesystem::remove(fifo));
        c.pump_media_completion();assert(!std::filesystem::exists(fifo));
        std::cout<<"PASS cancellation joins an actual blocked append before path removal, no late promotion\n";
    }
    static void chunk_boundary(const std::string& path) {
        AppController c(path+".session",path);seed(c);
        std::vector<std::uint8_t> bytes(1024U*1024U+17);for(std::size_t i=0;i<bytes.size();++i)bytes[i]=i%251;
        auto p=pending(c,Kind::Document,bytes.size());c.pending_media_=p;
        c.finish_media_result(event({bytes.begin(),bytes.end()-17}));drain(c);
        assert(!std::filesystem::exists(p.path)&&c.requested_media_.active);
        assert(read(p.path+".part")==std::vector<std::uint8_t>(bytes.begin(),bytes.end()-17));
        p.offset=1024U*1024U;c.pending_media_=p;c.finish_media_result(event({bytes.end()-17,bytes.end()}));drain(c);
        assert(read(p.path)==bytes&&!std::filesystem::exists(p.path+".part")&&!c.requested_media_.active);
        auto truncated=pending(c,Kind::Document,100);truncated.path=path+"-truncated.bin";c.pending_media_=truncated;
        c.finish_media_result(event({'a','b','c'}));drain(c);
        assert(!std::filesystem::exists(truncated.path)&&!std::filesystem::exists(truncated.path+".part"));
        assert(!c.requested_media_.active&&!c.media_failures_.empty());
        std::cout<<"PASS full chunk remains partial, final tail appended once; truncated document rejected\n";
    }
    static void append_mismatch(const std::string& path) {
        AppController c(path+".session",path);seed(c);auto p=pending(c,Kind::Document,6);p.offset=2;
        write(p.path+".part",{'a','b','c'});c.pending_media_=p;c.finish_media_result(event({'d','e','f','g'}));drain(c);
        assert(read(p.path+".part")==std::vector<std::uint8_t>({'a','b','c'}));
        assert(!std::filesystem::exists(p.path)&&!c.requested_media_.active&&!c.media_failures_.empty());
        std::cout<<"PASS stale append offset cannot overwrite/duplicate partial generation\n";
    }
    static void custom_thumbnail(const std::string& path,const std::vector<std::uint8_t>& image) {
        AppController c(path+".session",path);seed(c);auto p=pending(c,Kind::Sticker,image.size(),true);
        p.kind=Kind::Thumbnail;p.media.mime_type="image/webp";c.custom_emoji_documents_[0]=p.media;
        c.pending_media_=p;c.finish_media_result(event(image));assert(c.media_completion_.stage==2);
        assert(c.custom_emoji_documents_[0].thumbnail.empty());drain(c);
        assert(c.custom_emoji_documents_[0].thumbnail==image&&c.custom_emoji_documents_[0].thumbnail_width>0);
        assert(c.model_.status=="Chats ready"&&c.model_.detail=="Current conversation");
        std::cout<<"PASS custom thumbnail validated asynchronously with dimensions and silent publication\n";
    }
    static void picker_projection(const std::string& path,const std::vector<std::uint8_t>& bytes) {
        AppController c(path+".session",path);seed(c);auto p=pending(c,Kind::Sticker,bytes.size(),true);
        c.recent_stickers_={p.media};c.faved_stickers_={p.media};c.opened_sticker_pack_stickers_={p.media};c.rebuild_model();
        c.pending_media_=p;c.finish_media_result(event(bytes));drain(c);
        for(const auto* list:{&c.model_.recent_stickers,&c.model_.favorite_stickers,&c.model_.opened_sticker_pack})
            assert(list->size()==1&&list->front().local_path==p.path&&list->front().transfer_state==MediaTransferState::Ready);
        std::cout<<"PASS completed silent TGS refreshes all referencing picker projections\n";
    }
    static void avatars(const std::string& path) {
        AppController c(path+".session",path);seed(c);
        mtproto::ApiUser user;user.id=42;user.access_hash=99;user.has_access_hash=true;user.first_name="Photo";user.photo.known=true;user.photo.id=77;user.photo.dc_id=2;
        assert(c.ensure_user_dialog(user)==1);user.min=true;user.photo={};c.ensure_user_dialog(user);assert(c.contacts_[0].photo.id==77);
        user.photo.known=true;user.photo.id=78;user.photo.dc_id=2;c.ensure_user_dialog(user);assert(c.contacts_[0].photo.id==78);
        c.rebuild_model();const auto projected=std::find_if(c.model_.dialogs.begin(),c.model_.dialogs.end(),[](const Dialog& d){return d.id==42;});assert(projected!=c.model_.dialogs.end()&&projected->photo.id==78);
        const AvatarKey key{1,42,78};ui::clear_avatar_cache();
        ui::begin_avatar_frame(1,path,1);ui::draw_avatar_photo(key,0,0,13);
        ui::AvatarDownloadRequest request;const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!ui::take_avatar_download_request(request)){ui::pump_avatar_cache();assert(std::chrono::steady_clock::now()<end);std::this_thread::yield();}
        assert(c.current_avatar_request(request));Pending p;p.active=true;p.silent=true;p.kind=Kind::Avatar;p.avatar=request;p.peer=c.contacts_[0].peer;
        c.pending_media_=p;const auto previous_status=c.model_.status;c.finish_media_result(event(read("tests/fixtures/avatar-160.jpg")));
        while(!ui::draw_avatar_photo(key,0,0,13)){ui::pump_avatar_cache();assert(std::chrono::steady_clock::now()<end);std::this_thread::yield();}
        assert(c.model_.status==previous_status&&!c.media_completion_.active&&!c.pending_media_.active);
        // A removed photo invalidates even an otherwise matching in-flight ticket.
        ui::clear_avatar_cache();ui::begin_avatar_frame(1,path+"-stale",1);ui::draw_avatar_photo(key,0,0,13);
        while(!ui::take_avatar_download_request(request)){ui::pump_avatar_cache();assert(std::chrono::steady_clock::now()<end);std::this_thread::yield();}
        user.photo={};user.photo.known=true;c.ensure_user_dialog(user);assert(!c.current_avatar_request(request));
        p.avatar=request;c.pending_media_=p;auto before=ui::avatar_cache_stats();c.finish_media_result(event(read("tests/fixtures/avatar-160.jpg")));ui::pump_avatar_cache();assert(ui::avatar_cache_stats().decode_jobs==before.decode_jobs);
        ui::clear_avatar_cache();ui::begin_avatar_frame(1,path+"-sleep",1);ui::draw_avatar_photo(key,0,0,13);
        while(!ui::take_avatar_download_request(request)){ui::pump_avatar_cache();assert(std::chrono::steady_clock::now()<end);std::this_thread::yield();}
        c.requested_avatar_=request;c.reset_media_transport(true);assert(!ui::avatar_download_requested(request));ui::clear_avatar_cache();
        std::cout<<"PASS avatar controller: full/min/removed metadata, silent worker completion, stale result, suspend queue cancellation\n";
    }
    static void run(const std::string& root) {
        avatars(root+"/avatars");
        const auto image=ui::make_visual_fixture(13).model.messages.front().media.thumbnail;
        const auto webp=ui::make_visual_fixture(16).model.recent_stickers.front().thumbnail;
        const auto animation=tgs();const std::vector<std::uint8_t> opus={'O','g','g','S',0,0,0,0,'O','p','u','s','H','e','a','d',0};
        full_file(root+"/photo",Kind::Photo,image);full_file(root+"/sticker",Kind::Sticker,animation);
        full_file(root+"/custom",Kind::Sticker,animation,true);full_file(root+"/audio",Kind::Voice,opus);
        full_file(root+"/document",Kind::Document,{'a','b','c','d','e','f'});
        queue_busy(root+"/busy",image);presentation_reserve(root+"/reserve",image);append_cancellation_barrier(root+"/cancel-append");append_mismatch(root+"/offset");chunk_boundary(root+"/chunk");custom_thumbnail(root+"/thumb",webp);
        for(int i=0;i<3;++i)stale(root+"/stale"+std::to_string(i),image,i);
        invalid(root+"/bad-photo",Kind::Photo,false);invalid(root+"/bad-audio",Kind::Voice,false);
        invalid(root+"/bad-tgs",Kind::Sticker,false);invalid(root+"/bad-custom",Kind::Sticker,true);
        picker_projection(root+"/picker",animation);
    }
};
}
int main(){std::cout.setf(std::ios::unitbuf);char path[]="/tmp/tg3ds-media-completion-XXXXXX";assert(mkdtemp(path));
    app::AppControllerTestAccess::run(path);ui::shutdown_media_cpu();std::cout<<"PASS controller async media completion; artifacts "<<path<<"\n";}
