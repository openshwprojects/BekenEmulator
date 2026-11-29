#ifndef BK_NETSTACK_HTTP_H
#define BK_NETSTACK_HTTP_H

/* Framing for the offline client's single GET response (RFC 9112 sections
 * 6.3 and 7.1). An idle timeout does not prove a close-delimited body complete.
 * Unrecognized transfer codings and ambiguous lengths remain incomplete. */
namespace netstack {
static bool http_response_headers(const Bytes &data,StrList &lines,size_t &body) {
    lines.clear();size_t offset=0;
    for(;;) {
        const size_t end=data.find('\n',offset);
        if(end==std::string::npos)return false;
        std::string line=data.substr(offset,end-offset);
        if(!line.empty() && line[line.size()-1]=='\r')line.resize(line.size()-1);
        // RFC 9112 section2.2 permits LF field terminators, as emitted by
        // OpenBeken. Bare CR inside a field remains invalid. Body is untouched.
        if(line.find('\r')!=std::string::npos)return false;
        offset=end+1;
        if(line.empty()) {body=offset;return !lines.empty();}
        lines.push_back(line);
    }
}
static bool http_field(const std::string &line) {
    const size_t colon=line.find(':');
    if(colon==std::string::npos || !colon)return false;
    static const std::string punctuation="!#$%&'*+-.^_`|~";
    for(size_t i=0;i<colon;++i) {
        const char c=line[i];
        if(!((c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9')) &&
           punctuation.find(c)==std::string::npos)return false;
    }
    return true;
}
static bool http_number(const std::string &text,unsigned base,size_t &value) {
    if(text.empty())return false;
    value=0;
    for(size_t i=0;i<text.size();++i) {
        const char c=text[i];
        const unsigned digit=c>='0' && c<='9'?c-'0':c>='a' && c<='f'?c-'a'+10:
            c>='A' && c<='F'?c-'A'+10:base;
        if(digit>=base || value>(~size_t(0)-digit)/base)return false;
        value=value*base+digit;
    }
    return true;
}
static bool http_response_complete(const Bytes &data,bool fin) {
    StrList lines;size_t body=0;
    if(!http_response_headers(data,lines,body))return false;
    if(lines.empty() || lines[0].size()<12 ||
       (lines[0].compare(0,9,"HTTP/1.0 ") && lines[0].compare(0,9,"HTTP/1.1 ")))return false;
    size_t status=0;
    if(!http_number(lines[0].substr(9,3),10,status) || status<200 || status>599 ||
       (lines[0].size()>12 && lines[0][12]!=' '))return false;
    bool have_length=false,have_encoding=false;size_t length=0;
    for(size_t i=1;i<lines.size();++i) {
        const size_t colon=lines[i].find(':');
        if(!http_field(lines[i]))return false;
        const std::string name=lower(lines[i].substr(0,colon));
        const std::string value=strip(lines[i].substr(colon+1));
        if(name=="content-length") {
            size_t parsed=0;
            if(!http_number(value,10,parsed) || (have_length && length!=parsed))return false;
            have_length=true;length=parsed;
        } else if(name=="transfer-encoding") {
            if(have_encoding || lower(value)!="chunked")return false;
            have_encoding=true;
        }
    }
    if(have_encoding && have_length)return false;
    if(status==204 || status==304)return data.size()==body;
    if(!have_encoding)return have_length?data.size()-body==length:fin;
    size_t offset=body;
    for(;;) {
        const size_t line_end=data.find("\r\n",offset);
        if(line_end==std::string::npos)return false;
        const std::string line=data.substr(offset,line_end-offset);
        size_t count=0;
        if(!http_number(line.substr(0,line.find(';')),16,count))return false;
        offset=line_end+2;
        if(!count) {
            // Last chunk is followed by zero or more trailer field lines.
            for(;;) {
                const size_t trailer_end=data.find("\r\n",offset);
                if(trailer_end==std::string::npos)return false;
                if(trailer_end==offset)return trailer_end+2==data.size();
                if(!http_field(data.substr(offset,trailer_end-offset)))return false;
                offset=trailer_end+2;
            }
        }
        if(count>data.size()-offset || data.size()-offset-count<2)return false;
        offset+=count;
        if(data.compare(offset,2,"\r\n"))return false;
        offset+=2;
    }
}
}
#endif
