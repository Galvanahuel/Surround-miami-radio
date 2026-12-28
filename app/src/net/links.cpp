// Surround Test - ver links.hpp.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "net/links.hpp"

#include <strings.h>

namespace
{

bool id_text(const std::string &id, std::size_t min, std::size_t max)
{
    if (id.size() < min || id.size() > max)
        return false;
    for (char c : id)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-'))
            return false;
    return true;
}

std::string parameter(const std::string &query, const std::string &name)
{
    std::size_t at = 0;
    while (at < query.size())
    {
        std::size_t end = query.find_first_of("&#", at);
        if (end == std::string::npos)
            end = query.size();
        if (query.compare(at, name.size() + 1, name + "=") == 0)
            return query.substr(at + name.size() + 1, end - at - name.size() - 1);
        at = end + 1;
    }
    return {};
}

} // namespace

Link parse_link(std::string text)
{
    Link link;
    while (!text.empty() && static_cast<unsigned char>(text.back()) <= ' ')
        text.pop_back();
    std::size_t start = 0;
    while (start < text.size() && static_cast<unsigned char>(text[start]) <= ' ')
        ++start;
    text.erase(0, start);
    for (char c : text)
        if (static_cast<unsigned char>(c) <= ' ' || c == '"' || c == '\'' || c == '<' || c == '>')
            return link;
    if (id_text(text, 11, 11) && text.find('.') == std::string::npos)
    {
        link.video = text;
        return link;
    }
    if (strncasecmp(text.c_str(), "http://", 7) != 0 && strncasecmp(text.c_str(), "https://", 8) != 0)
    {
        if (text.find("://") != std::string::npos || text.find('.') == std::string::npos)
            return link;
        text = "https://" + text;
    }
    const std::size_t host_at = text.find("://") + 3;
    const std::size_t path_at = text.find_first_of("/?#", host_at);
    std::string host = text.substr(host_at, path_at == std::string::npos ? std::string::npos : path_at - host_at);
    if (host.empty())
        return link;
    for (char &c : host)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c + ('a' - 'A'));
    for (const char *prefix : {"www.", "m.", "music."})
        if (host.rfind(prefix, 0) == 0)
        {
            host.erase(0, std::string(prefix).size());
            break;
        }
    if (host != "youtube.com" && host != "youtu.be" && host != "youtube-nocookie.com")
    {
        link.url = text;
        return link;
    }
    const std::string rest = path_at == std::string::npos ? std::string() : text.substr(path_at);
    const std::size_t mark = rest.find('?');
    const std::string path = rest.substr(0, rest.find_first_of("?#"));
    const std::string query = mark == std::string::npos ? std::string() : rest.substr(mark + 1);
    std::string video = parameter(query, "v");
    if (host == "youtu.be" && path.size() > 1)
        video = path.substr(1, path.find('/', 1) == std::string::npos ? std::string::npos : path.find('/', 1) - 1);
    for (const char *prefix : {"/shorts/", "/live/", "/embed/", "/v/"})
        if (path.rfind(prefix, 0) == 0)
        {
            video = path.substr(std::string(prefix).size());
            video = video.substr(0, video.find('/'));
        }
    if (id_text(video, 11, 11))
        link.video = video;
    // Las listas "RD..." son mezclas que YouTube arma al vuelo: no se pueden leer.
    const std::string list = parameter(query, "list");
    if (id_text(list, 12, 80) && list.rfind("RD", 0) != 0)
        link.playlist = list;
    return link;
}
