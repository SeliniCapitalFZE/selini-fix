// Selini FIX API logon signature (spec v1.5, "Creating a Signature"):
//   preimage = SendingTime(52) SOH MsgSeqNum(34) SOH SenderCompID(49) SOH TargetCompID(56)
//   RawData(96) = base64url( HMAC-SHA256(hmac_secret, preimage) )
// SendingTime here must be byte-identical to tag 52 on the wire.
#pragma once

#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <stdexcept>
#include <string>
#include <string_view>

namespace fixauth
{

/// HMAC-SHA256(secret, data) rendered as URL-safe base64 ('-'/'_') WITH '='
/// padding, exactly matching the Selini FIX API v1.5 sample, whose Python
/// `base64.urlsafe_b64encode(...)` retains the padding.
inline std::string hmac_sha256_base64url(std::string_view secret, std::string_view data)
{
    unsigned char mac[EVP_MAX_MD_SIZE];
    unsigned int mac_len = 0;
    if (HMAC(EVP_sha256(), secret.data(), static_cast<int>(secret.size()),
             reinterpret_cast<const unsigned char*>(data.data()), data.size(), mac, &mac_len) == nullptr)
        throw std::runtime_error("HMAC-SHA256 computation failed");

    std::string out;
    out.resize(4 * ((mac_len + 2) / 3));  // EVP_EncodeBlock output length (includes '=' padding)
    const int n = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()), mac, static_cast<int>(mac_len));
    out.resize(static_cast<size_t>(n));

    for (char& c : out)
    {
        if (c == '+') c = '-';
        else if (c == '/') c = '_';
    }
    return out;
}

/// Sign a logon: HMAC over the SOH-joined (SendingTime, MsgSeqNum, Sender, Target).
inline std::string sign(std::string_view secret, std::string_view sending_time, std::string_view msg_seq_num,
                        std::string_view sender_comp_id, std::string_view target_comp_id)
{
    std::string preimage;
    preimage.reserve(sending_time.size() + msg_seq_num.size() + sender_comp_id.size() + target_comp_id.size() + 3);
    preimage.append(sending_time);
    preimage.push_back('\x01');
    preimage.append(msg_seq_num);
    preimage.push_back('\x01');
    preimage.append(sender_comp_id);
    preimage.push_back('\x01');
    preimage.append(target_comp_id);
    return hmac_sha256_base64url(secret, preimage);
}

}  // namespace fixauth
