#pragma once
void test_avatar_protocol() {
 using namespace tg3ds::mtproto;
 for(bool minimal:{false,true})for(int photo:{0,1,2}) {
  TlWriter w;w.put_u32(0x15ba6c40);for(int i=0;i<3;++i){w.put_u32(0x1cb5c415);w.put_i32(0);}w.put_u32(0x1cb5c415);w.put_i32(1);
  w.put_u32(0xb1b8cc83);w.put_u32(1|2|(minimal?(1<<20):0)|(photo?(1<<5):0));w.put_u32(0);w.put_i64(42);w.put_i64(999);w.put_string("Avatar");
  if(photo==1)w.put_u32(0x4f11bae1);
  if(photo==2){w.put_u32(0x82d1f706);w.put_u32(2);w.put_i64(1234567890123LL);w.put_bytes({1,20,20,55});w.put_i32(4);}
  DialogsResult result;std::string error;assert(parse_dialogs_result(w.take(),result,error));assert(result.users.size()==1);
  const auto& p=result.users[0].photo;assert(p.known==(!minimal||photo));assert(p.id==(photo==2?1234567890123LL:0));
  if(photo==2)assert(p.dc_id==4&&p.preview&&*p.preview==std::vector<std::uint8_t>({1,20,20,55}));
 }
 for(bool channel:{false,true})for(bool empty:{false,true}) {
  TlWriter w;w.put_u32(0x15ba6c40);for(int i=0;i<2;++i){w.put_u32(0x1cb5c415);w.put_i32(0);}w.put_u32(0x1cb5c415);w.put_i32(1);
  w.put_u32(channel?0xd49f34c6:0x41cbf256);w.put_u32(channel?(1<<13):0);if(channel)w.put_u32(0);w.put_i64(77);if(channel)w.put_i64(99);w.put_string("Photo group");
  if(empty)w.put_u32(0x37c1011c);else{w.put_u32(0x1c6e1c11);w.put_u32(2);w.put_i64(87654321012LL);w.put_bytes({1,9,9,44});w.put_i32(2);}
  if(!channel)w.put_i32(4);w.put_i32(1700000000);if(!channel)w.put_i32(1);w.put_u32(0x1cb5c415);w.put_i32(0);
  DialogsResult result;std::string error;assert(parse_dialogs_result(w.take(),result,error));assert(result.chats.size()==1);const auto& p=result.chats[0].photo;
  assert(p.known&&p.id==(empty?0:87654321012LL));if(!empty)assert(p.dc_id==2&&p.preview&&p.preview->size()==4);
 }
 // Constructor and small-size flag, typed peer, photo id, offset and bounded chunk.
 for(auto kind:{ApiPeerKind::User,ApiPeerKind::Chat,ApiPeerKind::Channel}){
  auto bytes=make_get_file_for_avatar({kind,42,99},777);TlReader r(bytes);std::uint32_t x;std::int64_t v;std::int32_t limit;
  assert(r.get_u32(x)&&x==0xbe5335be);assert(r.get_u32(x)&&x==0);assert(r.get_u32(x)&&x==0x37257e99);assert(r.get_u32(x)&&x==0);
  assert(r.get_u32(x)&&x==(kind==ApiPeerKind::User?0xdde8a54cU:kind==ApiPeerKind::Chat?0x35a95cb9U:0x27bcbbfcU));
  assert(r.get_i64(v)&&v==42);if(kind!=ApiPeerKind::Chat)assert(r.get_i64(v)&&v==99);
  assert(r.get_i64(v)&&v==777);assert(r.get_i64(v)&&v==0);assert(r.get_i32(limit)&&limit==128*1024);assert(r.remaining()==0);
 }
 assert(make_get_file_for_avatar({ApiPeerKind::User,42,99},0).empty());
}
