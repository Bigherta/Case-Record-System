#pragma once
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace httplib
{
class Client;
}

namespace archive
{
class ClusterClient
{
  public:
    struct Image
    {
        int status = 0;
        std::string etag, bytes;
    };
    ~ClusterClient();
    static std::unique_ptr<ClusterClient> configured();
    Image read(const std::string &etag);
    // Advance the confirmed image only on success. A lost reply is retried
    // with the same ID, representation and condition; false means CAS failed.
    bool publish(Image &confirmed, std::string_view bytes);

  private:
    enum class Method { get, put, patch };
    Image request(Method method, const std::string &etag, const std::string &id, std::string_view data);
    std::vector<std::unique_ptr<httplib::Client>> peers;
    std::string token, path;
    size_t preferred = 0;
    bool accepts_delta = false;
};
} // namespace archive
