#pragma once

// Lightweight tracker for Bedrock ModalForm packets:
//   100 = ModalFormRequestPacket (inbound)
//   101 = ModalFormResponsePacket (outbound)
//   310 = ClientboundCloseFormPacket (inbound)
// Leaving a server closes its forms without any of these, so a login, a StartGame or a
// Disconnect also ends the active form.
// No Windows or game dependencies, so unit tests run standalone.

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace modal_form {

inline constexpr int kLoginId = 1;
inline constexpr int kDisconnectId = 5;
inline constexpr int kStartGameId = 11;
inline constexpr int kModalFormRequestId = 100;
inline constexpr int kModalFormResponseId = 101;
inline constexpr int kClientboundCloseFormId = 310;

struct FormSummary {
    bool active = false;
    std::uint32_t form_id = 0;
    std::string json;
    std::uint64_t seen_count = 0;
    bool has_last_response = false;
    std::uint32_t last_response_form_id = 0;
    bool last_response_cancelled = false;
    int last_cancel_reason = -1;
};

namespace detail {

inline bool read_varuint32(std::string_view& data, std::uint32_t& out)
{
    std::uint32_t value = 0;
    int shift = 0;
    while (!data.empty() && shift < 35)
    {
        const auto byte = static_cast<std::uint8_t>(data.front());
        data.remove_prefix(1);
        value |= static_cast<std::uint32_t>(byte & 0x7Fu) << shift;
        if ((byte & 0x80u) == 0)
        {
            out = value;
            return true;
        }
        shift += 7;
    }
    return false;
}

inline bool read_string(std::string_view& data, std::string_view& out)
{
    std::uint32_t len = 0;
    if (!read_varuint32(data, len) || len > data.size())
        return false;
    out = data.substr(0, len);
    data.remove_prefix(len);
    return true;
}

inline bool read_u8(std::string_view& data, std::uint8_t& out)
{
    if (data.empty())
        return false;
    out = static_cast<std::uint8_t>(data.front());
    data.remove_prefix(1);
    return true;
}

inline std::string text_field(const nlohmann::json& j, const char* key)
{
    auto it = j.find(key);
    if (it != j.end() && it->is_string())
        return it->get<std::string>();
    return {};
}

} // namespace detail

class ModalFormTracker {
  public:
    // Runs on a game thread, so it only copies the form's JSON; summary() parses it.
    bool observe(bool outbound, int packet_id, std::string_view body)
    {
        if (!outbound && packet_id == kModalFormRequestId)
        {
            std::uint32_t form_id = 0;
            std::string_view json_sv;
            if (!detail::read_varuint32(body, form_id) || !detail::read_string(body, json_sv))
                return false;

            std::string json(json_sv);
            std::lock_guard lock(mutex_);
            state_.active = true;
            state_.form_id = form_id;
            state_.json = std::move(json);
            ++state_.seen_count;
            return true;
        }

        if (outbound && packet_id == kModalFormResponseId)
        {
            std::uint32_t form_id = 0;
            std::uint8_t has_data = 0;
            if (!detail::read_varuint32(body, form_id) || !detail::read_u8(body, has_data))
                return false;
            if (has_data != 0)
            {
                std::string_view ignored;
                if (!detail::read_string(body, ignored))
                    return false;
            }
            std::uint8_t has_cancel = 0;
            std::uint8_t cancel_reason = 0;
            bool cancelled = false;
            if (detail::read_u8(body, has_cancel) && has_cancel != 0)
            {
                cancelled = true;
                if (!detail::read_u8(body, cancel_reason))
                    return false;
            }

            std::lock_guard lock(mutex_);
            state_.has_last_response = true;
            state_.last_response_form_id = form_id;
            state_.last_response_cancelled = cancelled;
            state_.last_cancel_reason = cancelled ? static_cast<int>(cancel_reason) : -1;
            if (state_.active && state_.form_id == form_id)
                state_.active = false;
            return true;
        }

        if (outbound ? packet_id == kLoginId
                     : (packet_id == kClientboundCloseFormId || packet_id == kDisconnectId ||
                        packet_id == kStartGameId))
        {
            std::lock_guard lock(mutex_);
            state_.active = false;
            return true;
        }

        return false;
    }

    FormSummary snapshot() const
    {
        std::lock_guard lock(mutex_);
        return state_;
    }

    nlohmann::json summary() const
    {
        const FormSummary s = snapshot();
        nlohmann::json j{
            {"active", s.active},
            {"seen_count", s.seen_count},
        };
        if (s.active || s.seen_count > 0)
        {
            j["form_id"] = s.form_id;
            const auto form = nlohmann::json::parse(s.json, nullptr, false);
            if (form.is_object())
            {
                for (const char* key : {"type", "title"})
                    if (std::string text = detail::text_field(form, key); !text.empty())
                        j[key] = std::move(text);
            }
            j["json_bytes"] = s.json.size();
        }
        if (s.has_last_response)
        {
            j["last_response_form_id"] = s.last_response_form_id;
            j["last_response_cancelled"] = s.last_response_cancelled;
            if (s.last_response_cancelled)
                j["last_cancel_reason"] = s.last_cancel_reason;
        }
        return j;
    }

  private:
    mutable std::mutex mutex_;
    FormSummary state_;
};

} // namespace modal_form
