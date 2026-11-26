#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <xuna/base/Sha256.h>
#include <xuna/identity/IdentityRecord.h>
namespace xuna {
// Identity V2 device proof (contract draft §4; backend identity/domain/
// device_proof.py). The device signs SHA-256 of
//   "xuna.proof.v1" 0x00 | nonce[32] | petId[16] | purpose u8 | generation u32 LE
//   | SHA-256(payload)[32]
// with its ECDSA P-256 key. For Bind the payload is the device's own
// uncompressed public key, so a proof cannot be replayed for another key.
// Projection proofs are refused until the device can hash its own export.
// Session (DC-4) is signed only for the board's own cloud connection, never over BLE.
// Approve (ADR-0020 F3-M1) requires physical button confirmation after displaying the
// 6-digit matching short code; Stop (F3-M3) signs an immediate emergency stop proof.
enum class ProofPurpose : uint8_t { Bind=1,Projection=2,Session=3,Approve=4,Stop=5 };
enum class ProofStatus : uint8_t {
  Idle=0,Pending=1,Ok=2,InvalidRequest=3,UnsupportedPurpose=4,NotReady=5,Failed=6,
  AwaitingConfirm=7,Rejected=8
};
// Firmware adapter (mbedTLS). Keeps the private key; never exposes it.
class IDeviceSigner {
 public:
  virtual ~IDeviceSigner() {}
  virtual bool ready() const=0;
  virtual const uint8_t* publicKey() const=0;  // 65-byte uncompressed SEC1
  virtual bool sign(const uint8_t digest[32],uint8_t signature[64])=0;  // r||s
};
struct DeviceProof {
  static constexpr size_t kMessageSize=99,kNonceSize=32,kPublicKeySize=65,kSignatureSize=64;
  static constexpr size_t kRequestSize=40,kApproveRequestSize=72,kResponseSize=141;
  static constexpr size_t kTargetHashSize=32,kShortCodeDigits=6;
  static constexpr size_t kApprovePayloadSize=kTargetHashSize+kShortCodeDigits;
  static constexpr size_t kStopPayloadSize=13;
  static void message(const uint8_t nonce[kNonceSize],const uint8_t petId[16],ProofPurpose purpose,
                      uint32_t generation,const uint8_t* payload,size_t payloadSize,
                      uint8_t out[kMessageSize]){
    static const char kDomain[]="xuna.proof.v1";  // + NUL = 14 bytes
    std::memcpy(out,kDomain,14);
    std::memcpy(out+14,nonce,kNonceSize);
    std::memcpy(out+46,petId,16);
    out[62]=static_cast<uint8_t>(purpose);
    IdentityRecord::put32(out+63,generation);
    Sha256::hash(payload,payloadSize,out+67);
  }
  // Deterministic 6-digit matching code displayed on both phone and pet screen (ADR-0020):
  //   be32(SHA-256("xuna.cosign.code.v1\0" | nonce[32] | targetSha256[32])[0..3]) % 1000000
  static void cosignShortCode(const uint8_t nonce[kNonceSize],
                              const uint8_t targetSha256[kTargetHashSize],
                              char out[kShortCodeDigits+1]){
    static const char kCodeDomain[]="xuna.cosign.code.v1";  // + NUL = 20 bytes
    uint8_t buf[20+kNonceSize+kTargetHashSize];
    std::memcpy(buf,kCodeDomain,20);
    std::memcpy(buf+20,nonce,kNonceSize);
    std::memcpy(buf+52,targetSha256,kTargetHashSize);
    uint8_t digest[Sha256::kSize];
    Sha256::hash(buf,sizeof(buf),digest);
    uint32_t num=(uint32_t(digest[0])<<24)|(uint32_t(digest[1])<<16)|
                 (uint32_t(digest[2])<<8)|uint32_t(digest[3]);
    num%=1000000u;
    for(int i=5;i>=0;--i){out[i]=char('0'+(num%10u));num/=10u;}
    out[kShortCodeDigits]='\0';
  }
  static void approvePayload(const uint8_t targetSha256[kTargetHashSize],
                             const char shortCode[kShortCodeDigits],
                             uint8_t out[kApprovePayloadSize]){
    std::memcpy(out,targetSha256,kTargetHashSize);
    std::memcpy(out+kTargetHashSize,shortCode,kShortCodeDigits);
  }
  static const uint8_t* stopPayload(){
    static const uint8_t kStop[kStopPayloadSize]={
      'x','u','n','a','.','e','s','t','o','p','.','v','1'
    };
    return kStop;
  }
};
// One proof at a time. BLE writes `accept`:
//   Bind (1) / Stop (5) — 40 B:
//     0 ver=1, 1 size=40, 2 purpose, 3 reserved=0, 4..7 requestId u32 LE (≠0), 8..39 nonce.
//   Approve (4) — 72 B (ADR-0020):
//     0 ver=1, 1 size=72, 2 purpose=4, 3 reserved=0, 4..7 requestId u32 LE (≠0),
//     8..39 nonce, 40..71 targetSha256. Enters AwaitingConfirm until confirmApprove().
// `poll` (main loop) signs a pending request. `encode` gives the 141-byte READ value:
//   0 ver=1, 1 size=141, 2 purpose, 3 status, 4..7 requestId, 8..11 generation,
//   12..76 publicKey, 77..140 signature (zero unless status Ok).
class ProofService {
  uint8_t nonce_[DeviceProof::kNonceSize]={};
  uint8_t targetHash_[DeviceProof::kTargetHashSize]={};
  char shortCode_[DeviceProof::kShortCodeDigits+1]={};
  uint8_t signature_[DeviceProof::kSignatureSize]={};
  uint8_t purpose_=0;
  ProofStatus status_=ProofStatus::Idle;
  uint32_t requestId_=0,generation_=0;
  bool keyShown_=false;
 public:
  // Returns false (and keeps the current proof) while one is pending or awaiting button confirmation.
  // Exception (ADR-0020 F3-M3): a valid 40-byte BLE Stop request preempts AwaitingConfirm immediately.
  bool accept(const uint8_t* bytes,size_t size){
    const bool isStopPreempt=status_==ProofStatus::AwaitingConfirm&&bytes&&
                             size==DeviceProof::kRequestSize&&bytes[0]==1&&
                             bytes[1]==DeviceProof::kRequestSize&&
                             bytes[2]==static_cast<uint8_t>(ProofPurpose::Stop)&&
                             bytes[3]==0&&IdentityRecord::get32(bytes+4)!=0;
    if(status_==ProofStatus::Pending||(status_==ProofStatus::AwaitingConfirm&&!isStopPreempt))
      return false;
    std::memset(signature_,0,sizeof(signature_));
    std::memset(targetHash_,0,sizeof(targetHash_));
    std::memset(shortCode_,0,sizeof(shortCode_));
    keyShown_=false;generation_=0;
    const bool validSize=(size==DeviceProof::kRequestSize||size==DeviceProof::kApproveRequestSize);
    if(!bytes||!validSize||bytes[0]!=1||bytes[1]!=uint8_t(size)||bytes[3]!=0){
      purpose_=(bytes&&size>2)?bytes[2]:0;
      requestId_=(bytes&&size>=8)?IdentityRecord::get32(bytes+4):0;
      status_=ProofStatus::InvalidRequest;return true;
    }
    purpose_=bytes[2];requestId_=IdentityRecord::get32(bytes+4);
    std::memcpy(nonce_,bytes+8,sizeof(nonce_));
    if(!requestId_){status_=ProofStatus::InvalidRequest;return true;}
    if(purpose_==static_cast<uint8_t>(ProofPurpose::Bind)||
       purpose_==static_cast<uint8_t>(ProofPurpose::Stop)){
      status_=(size==DeviceProof::kRequestSize)?ProofStatus::Pending:ProofStatus::InvalidRequest;
    }else if(purpose_==static_cast<uint8_t>(ProofPurpose::Approve)){
      if(size!=DeviceProof::kApproveRequestSize){
        status_=ProofStatus::InvalidRequest;
      }else{
        std::memcpy(targetHash_,bytes+40,sizeof(targetHash_));
        DeviceProof::cosignShortCode(nonce_,targetHash_,shortCode_);
        status_=ProofStatus::AwaitingConfirm;
      }
    }else{
      status_=ProofStatus::UnsupportedPurpose;
    }
    return true;
  }
  // Physical board E-Stop trigger (ADR-0020 F3-M3): preempts AwaitingConfirm so stop is immediate.
  bool requestLocalStop(uint32_t requestId,const uint8_t nonce[DeviceProof::kNonceSize]){
    if(!requestId||!nonce||status_==ProofStatus::Pending)return false;
    std::memset(signature_,0,sizeof(signature_));
    std::memset(targetHash_,0,sizeof(targetHash_));
    std::memset(shortCode_,0,sizeof(shortCode_));
    keyShown_=false;generation_=0;
    purpose_=static_cast<uint8_t>(ProofPurpose::Stop);
    requestId_=requestId;
    std::memcpy(nonce_,nonce,sizeof(nonce_));
    status_=ProofStatus::Pending;
    return true;
  }
  // Physical GPIO0 confirm after the owner visually verifies `pendingShortCode()`.
  bool confirmApprove(){
    if(status_!=ProofStatus::AwaitingConfirm||
       purpose_!=static_cast<uint8_t>(ProofPurpose::Approve))return false;
    status_=ProofStatus::Pending;
    return true;
  }
  // Physical GPIO14 reject: clears target state and exposes zero signature.
  bool rejectApprove(){
    if(status_!=ProofStatus::AwaitingConfirm||
       purpose_!=static_cast<uint8_t>(ProofPurpose::Approve))return false;
    std::memset(targetHash_,0,sizeof(targetHash_));
    std::memset(shortCode_,0,sizeof(shortCode_));
    std::memset(signature_,0,sizeof(signature_));
    status_=ProofStatus::Rejected;
    return true;
  }
  // 6-digit matching code for screen display while AwaitingConfirm, else empty string.
  const char* pendingShortCode() const {
    return status_==ProofStatus::AwaitingConfirm?shortCode_:"";
  }
  // identity: Ready record or null. Returns true when the READ value changed.
  // Never signs while AwaitingConfirm (anti-blind-signing invariant).
  bool poll(const IdentityRecord* identity,uint32_t generation,IDeviceSigner& signer){
    if(status_!=ProofStatus::Pending)return false;
    if(!identity||!identity->valid()||!signer.ready()){status_=ProofStatus::NotReady;return true;}
    uint8_t message[DeviceProof::kMessageSize],digest[Sha256::kSize];
    if(purpose_==static_cast<uint8_t>(ProofPurpose::Bind)){
      DeviceProof::message(nonce_,identity->petId,ProofPurpose::Bind,generation,
                           signer.publicKey(),DeviceProof::kPublicKeySize,message);
    }else if(purpose_==static_cast<uint8_t>(ProofPurpose::Approve)){
      uint8_t payload[DeviceProof::kApprovePayloadSize];
      DeviceProof::approvePayload(targetHash_,shortCode_,payload);
      DeviceProof::message(nonce_,identity->petId,ProofPurpose::Approve,generation,
                           payload,sizeof(payload),message);
    }else if(purpose_==static_cast<uint8_t>(ProofPurpose::Stop)){
      DeviceProof::message(nonce_,identity->petId,ProofPurpose::Stop,generation,
                           DeviceProof::stopPayload(),DeviceProof::kStopPayloadSize,message);
    }else{
      status_=ProofStatus::UnsupportedPurpose;
      return true;
    }
    Sha256::hash(message,sizeof(message),digest);
    generation_=generation;keyShown_=true;
    status_=signer.sign(digest,signature_)?ProofStatus::Ok:ProofStatus::Failed;
    if(status_!=ProofStatus::Ok)std::memset(signature_,0,sizeof(signature_));
    return true;
  }
  void reset(){*this=ProofService();}
  ProofStatus status() const { return status_; }
  void encode(const IDeviceSigner& signer,uint8_t out[DeviceProof::kResponseSize]) const {
    std::memset(out,0,DeviceProof::kResponseSize);
    out[0]=1;out[1]=uint8_t(DeviceProof::kResponseSize);out[2]=purpose_;out[3]=static_cast<uint8_t>(status_);
    IdentityRecord::put32(out+4,requestId_);IdentityRecord::put32(out+8,generation_);
    if(keyShown_&&signer.ready())std::memcpy(out+12,signer.publicKey(),DeviceProof::kPublicKeySize);
    if(status_==ProofStatus::Ok)std::memcpy(out+77,signature_,DeviceProof::kSignatureSize);
  }
};
}  // namespace xuna
