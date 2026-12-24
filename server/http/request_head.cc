#include "request_head.h"

#include <algorithm>
#include <cstring>
#include <strings.h>
#include <utility>

#include "jpip/request/request.h"

using namespace std;

namespace {

const size_t MAX_INITIAL_REQUEST_LINE = 2048;
const size_t MAX_REQUEST_HEADERS = 4096;

string Trim(const string &value) {
    size_t begin = 0;
    while (begin < value.size() &&
           (value[begin] == ' ' || value[begin] == '\t'))
        begin++;
    size_t end = value.size();
    while (end > begin &&
           (value[end - 1] == ' ' || value[end - 1] == '\t'))
        end--;
    return value.substr(begin, end - begin);
}

// Remove and return the trimmed text before the first separator.
string TakeField(string *rest, char separator) {
    size_t end = rest->find(separator);
    string field = Trim(rest->substr(0, end));
    rest->erase(0, end == string::npos ? end : end + 1);
    return field;
}

bool HasToken(string value, const char *token) {
    while (!value.empty())
        if (!strcasecmp(TakeField(&value, ',').c_str(), token))
            return true;
    return false;
}

// Whether any entry of a list of codings is gzip with a weight other than zero.
bool AcceptsGzip(string value) {
    while (!value.empty()) {
        string parameters = TakeField(&value, ',');
        if (strcasecmp(TakeField(&parameters, ';').c_str(), "gzip"))
            continue;
        bool accepted = true;
        while (!parameters.empty()) {
            string weight = TakeField(&parameters, ';');
            string name = TakeField(&weight, '=');
            if (!strcasecmp(name.c_str(), "q") && !weight.empty() &&
                Trim(weight).find_first_not_of("0.") == string::npos)
                accepted = false;
        }
        if (accepted)
            return true;
    }
    return false;
}

}

namespace server {

RequestHeadParser::RequestHeadParser() {
    Reset();
}

void RequestHeadParser::Reset() {
    request = RequestHead();
    header_name.clear();
    header_value.clear();
    head_size = 0;
    line_size = 0;
    line_complete = false;
    host_count = 0;
    content_length_count = 0;
    malformed = false;
    // Callbacks are shared; parser.data identifies the individual parser.
    static const llhttp_settings_t settings = [] {
        llhttp_settings_t result;
        llhttp_settings_init(&result);
        result.on_url = ReadTarget;
        result.on_header_field = ReadHeaderName;
        result.on_header_value = ReadHeaderValue;
        result.on_header_value_complete = FinishHeader;
        result.on_headers_complete = FinishHead;
        return result;
    }();
    llhttp_init(&parser, HTTP_REQUEST, &settings);
    parser.data = this;
}

int RequestHeadParser::ReadTarget(llhttp_t *parser, const char *data,
                                  size_t length) noexcept {
    RequestHeadParser *self = static_cast<RequestHeadParser *>(parser->data);
    self->request.target.append(data, length);
    return HPE_OK;
}

int RequestHeadParser::ReadHeaderName(llhttp_t *parser, const char *data,
                                      size_t length) noexcept {
    RequestHeadParser *self = static_cast<RequestHeadParser *>(parser->data);
    self->header_name.append(data, length);
    return HPE_OK;
}

int RequestHeadParser::ReadHeaderValue(llhttp_t *parser, const char *data,
                                       size_t length) noexcept {
    RequestHeadParser *self = static_cast<RequestHeadParser *>(parser->data);
    self->header_value.append(data, length);
    return HPE_OK;
}

int RequestHeadParser::FinishHeader(llhttp_t *parser) noexcept {
    RequestHeadParser *self = static_cast<RequestHeadParser *>(parser->data);
    self->ProcessHeader();
    self->header_name.clear();
    self->header_value.clear();
    return HPE_OK;
}

int RequestHeadParser::FinishHead(llhttp_t *parser) noexcept {
    RequestHeadParser *self = static_cast<RequestHeadParser *>(parser->data);
    if (llhttp_get_method(parser) != HTTP_GET ||
        llhttp_get_http_major(parser) != 1 ||
        llhttp_get_http_minor(parser) != 1 ||
        self->host_count != 1 || self->malformed)
        return HPE_USER;
    return HPE_PAUSED;
}

void RequestHeadParser::ProcessHeader() {
    string value = Trim(header_value);
    if (!strcasecmp(header_name.c_str(), "Host")) {
        host_count++;
        if (value.empty())
            malformed = true;
    } else if (!strcasecmp(header_name.c_str(), "Accept-Encoding")) {
        if (AcceptsGzip(value))
            request.accepts_gzip = true;
    } else if (!strcasecmp(header_name.c_str(), "Connection")) {
        if (HasToken(value, "close"))
            request.close = true;
    } else if (!strcasecmp(header_name.c_str(), "Content-Length")) {
        content_length_count++;
        if (content_length_count != 1)
            malformed = true;
        if (value != "0") {
            bool zero = !value.empty() &&
                    value.find_first_not_of('0') == string::npos;
            if (zero)
                malformed = true;
            else
                request.unsupported_body = true;
        }
    } else if (!strcasecmp(header_name.c_str(), "Transfer-Encoding")) {
        request.unsupported_body = true;
    }
}

void RequestHeadParser::CountBytes(const char *data, size_t length) {
    head_size += length;
    if (line_complete)
        return;

    const char *newline = static_cast<const char *>(memchr(data, '\n', length));
    if (newline) {
        line_size += newline - data + 1;
        line_complete = true;
    } else {
        line_size += length;
    }
}

RequestHeadParser::Result RequestHeadParser::Parse(const char *data,
                                                   size_t length,
                                                   size_t *consumed) {
    llhttp_errno_t result = llhttp_execute(&parser, data, length);
    const char *position = llhttp_get_error_pos(&parser);
    if (result == HPE_OK) {
        *consumed = length;
    } else if (position != NULL && position >= data &&
               position <= data + length) {
        *consumed = position - data;
    } else {
        *consumed = 0;
    }
    CountBytes(data, *consumed);

    if ((!line_complete && line_size >= MAX_INITIAL_REQUEST_LINE) ||
        line_size > MAX_INITIAL_REQUEST_LINE ||
        (line_complete && head_size - line_size > MAX_REQUEST_HEADERS))
        return TOO_LARGE;
    if (result == HPE_PAUSED)
        return COMPLETE;
    if (result == HPE_OK)
        return INCOMPLETE;
    return MALFORMED;
}

bool RequestHeadParser::HasCompleteJPIPRequestLine() {
    return line_complete && llhttp_get_method(&parser) == HTTP_GET &&
           llhttp_get_http_major(&parser) == 1 &&
           llhttp_get_http_minor(&parser) == 1 && HasJPIPRoute();
}

bool RequestHeadParser::HasJPIPRoute() const {
    return jpip::HasRoutingParameter(request.target);
}

const string &RequestHeadParser::GetTarget() const {
    return request.target;
}

RequestHead RequestHeadParser::TakeRequest() {
    RequestHead result = std::move(request);
    Reset();
    return result;
}

}
