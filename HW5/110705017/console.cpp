#include <iostream>
#include <string>
#include <sstream>
#include <vector>
#include <fstream>
#include <boost/asio.hpp>
#include <boost/system/error_code.hpp>
#include <boost/format.hpp>
#include <boost/algorithm/string.hpp>
#include <memory>

using namespace std;
using namespace boost::asio;
using namespace boost::asio::ip;

// SOCKS4 protocol constants
constexpr uint8_t SOCKS_VERSION = 4;
constexpr uint8_t CMD_CONNECT = 1;
constexpr uint8_t REPLY_SUCCESS = 90;
constexpr uint8_t REPLY_FAILED = 91;

struct ShellServer {
    string host;
    string port;
    string file;
};

vector<ShellServer> shellserver;
string socks_host;
string socks_port;

void parse_query_string() {
    // Get query string from env var
    const char* query_string = getenv("QUERY_STRING");
    if (!query_string) {
        cout << "Content-type: text/plain\r\n\r\n";
        cout << "Error: No query string provided" << endl;
        return;
    }

    stringstream ss(query_string);
    string token;
    string h[5], p[5], f[5];

    // Parse all parameters first
    while (getline(ss, token, '&')) {
        size_t pos = token.find('=');
        if (pos == string::npos) continue;
        
        string key = token.substr(0, pos);
        string value = token.substr(pos + 1);
        
        if (key == "sh") {
            socks_host = value;
        } else if (key == "sp") {
            socks_port = value;
        } else if (key.size() == 2 && isdigit(key[1])) {
            int idx = key[1] - '0';
            if (idx >= 0 && idx < 5) {
                if (key[0] == 'h') h[idx] = value;
                else if (key[0] == 'p') p[idx] = value;
                else if (key[0] == 'f') f[idx] = value;
            }
        }
    }

    // Build shellserver vector from parsed arrays
    for (int i = 0; i < 5; i++) {
        if (!h[i].empty()) {  // Only add if host is not empty
            shellserver.push_back(ShellServer{h[i], p[i], f[i]});
        }
    }
}

void output_html_header() {
    cout << "Content-type: text/html\r\n\r\n" << flush;

    boost::format fmt(
        "<!DOCTYPE html>"
        "<html lang=\"en\">"
        "  <head>"
        "    <meta charset=\"UTF-8\" />"
        "    <title>NP Project 5 Sample Console</title>"
        "    <link"
        "      rel=\"stylesheet\""
        "      href=\"https://cdn.jsdelivr.net/npm/bootstrap@4.5.3/dist/css/bootstrap.min.css\""
        "      integrity=\"sha384-TX8t27EcRE3e/ihU7zmQxVncDAy5uIKz4rEkgIXeMed4M0jlfIDPvg6uqKI2xXr2\""
        "      crossorigin=\"anonymous\""
        "    />"
        "    <link"
        "      href=\"https://fonts.googleapis.com/css?family=Source+Code+Pro\""
        "      rel=\"stylesheet\""
        "    />"
        "    <link"
        "      rel=\"icon\""
        "      type=\"image/png\""
        "      href=\"https://cdn0.iconfinder.com/data/icons/small-n-flat/24/678068-terminal-512.png\""
        "    />"
        "    <style>"
        "      * {"
        "        font-family: 'Source Code Pro', monospace;"
        "        font-size: 1rem !important;"
        "      }"
        "      body {"
        "        background-color: #212529;"
        "      }"
        "      pre {"
        "        color: #cccccc;"
        "      }"
        "      b {"
        "        color: #01b468;"
        "      }"
        "    </style>"
        "  </head>"
        "  <body>"
        "    <table class=\"table table-dark table-bordered\">"
        "      <thead>"
        "        <tr>"
        "          %1%"  // Placeholder for <th> elements
        "        </tr>"
        "      </thead>"
        "      <tbody>"
        "        <tr>"
        "          %2%"  // Placeholder for <td> elements
        "        </tr>"
        "      </tbody>"
        "    </table>"
        "  </body>"
        "</html>"
    );
    
    string th, td;
    for (const ShellServer& shell : shellserver) {
        string ip_port = shell.host + ':' + shell.port;
        th += R"(<th scope="col">)" + ip_port + R"(</th>)";
        td += R"(<td><pre id=")" + ip_port + R"(" class="mb-0"></pre></td>)";
    }

    cout << fmt % th % td << flush;
}

// TCP client class for handling connections to remote servers
class ShellClient : public enable_shared_from_this<ShellClient> {
public:
    ShellClient(io_context& io_context, int id) 
        : resolver_(io_context), 
            socket_(io_context), 
            id(id),
            read_buffer_(1024) {}

    void start(){
        do_resolve();
    }

private:
    tcp::resolver resolver_;
    tcp::socket socket_;
    tcp::resolver::results_type endpoint_;
    int id;
    ifstream input;
    vector<char> read_buffer_;
    array<unsigned char, 8> reply_;  // For SOCKS reply

    void do_resolve() {
        auto self(shared_from_this());
        resolver_.async_resolve(socks_host, socks_port,
            [this, self](boost::system::error_code ec, tcp::resolver::results_type result) {
                if (!ec) {
                    endpoint_ = result;
                    do_connect();
                } else {
                    cerr << "[!] Error resolving: " << ec.message() << endl;
                    socket_.close();
                }
            });
    }

    void do_connect() {
        auto self(shared_from_this());
        async_connect(socket_, endpoint_,
                [this, self](boost::system::error_code ec, tcp::endpoint ed) {
                if (!ec) {
                    do_socks();
                } else {
                    cerr << "[!] Error connecting: " << ec.message() << endl;
                    socket_.close();
                }
            });
    }

    void do_socks() {
        auto self(shared_from_this());
        
        // Debug output
        cerr << "[DEBUG] Starting SOCKS connection to " << shellserver[id].host << ":" << shellserver[id].port << endl;
        cerr << "[DEBUG] Using SOCKS server: " << socks_host << ":" << socks_port << endl;
        
        // First resolve the target host to get IP address
        resolver_.async_resolve(shellserver[id].host, shellserver[id].port,
            [this, self](boost::system::error_code ec, tcp::resolver::results_type results) {
                if (!ec) {
                    auto endpoint = *results.begin();
                    auto ip_bytes = endpoint.endpoint().address().to_v4().to_bytes();
                    uint16_t target_port = static_cast<uint16_t>(stoi(shellserver[id].port));

                    cerr << "[DEBUG] Resolved target IP: " 
                         << (int)ip_bytes[0] << "." << (int)ip_bytes[1] << "." 
                         << (int)ip_bytes[2] << "." << (int)ip_bytes[3] 
                         << ":" << target_port << endl;

                    // Create SOCKS4 request
                    array<unsigned char, 9> socks_request = {
                        0x04, // VN: Version 4
                        0x01, // CD: Command code (CONNECT)
                        static_cast<unsigned char>((target_port >> 8) & 0xFF), // DSTPORT high byte
                        static_cast<unsigned char>(target_port & 0xFF),        // DSTPORT low byte
                        ip_bytes[0], ip_bytes[1], ip_bytes[2], ip_bytes[3],    // DSTIP
                        0x00 // NULL terminated USERID (empty)
                    };

                    cerr << "[DEBUG] Sending SOCKS4 request..." << endl;

                    // Send SOCKS4 request
                    async_write(socket_, buffer(socks_request),
                        [this, self](boost::system::error_code ec, size_t bytes_sent) {
                            if (!ec) {
                                cerr << "[DEBUG] SOCKS request sent (" << bytes_sent << " bytes)" << endl;
                                read_socks_reply();
                            } else {
                                cerr << "[!] Error sending SOCKS request: " << ec.message() << endl;
                                socket_.close();
                            }
                        });
                } else {
                    cerr << "[!] Error resolving target host: " << ec.message() << endl;
                    socket_.close();
                }
            });
    }

    void read_socks_reply() {
        auto self(shared_from_this());
        cerr << "[DEBUG] Reading SOCKS reply..." << endl;
        
        async_read(socket_, buffer(reply_, 8),
            [this, self](boost::system::error_code ec, size_t bytes_read) {
                if (!ec) {
                    cerr << "[DEBUG] SOCKS reply received (" << bytes_read << " bytes): ";
                    for (int i = 0; i < 8; i++) {
                        cerr << "0x" << hex << (int)reply_[i] << " ";
                    }
                    cerr << dec << endl;
                    
                    if (reply_[1] == 0x5A) {
                        cerr << "[DEBUG] SOCKS connection successful!" << endl;
                        // SOCKS connection successful, open input file and start communication
                        input.open("./test_case/" + shellserver[id].file);
                        if (!input.is_open()) {
                            cerr << "[!] " << shellserver[id].file << " open failed" << endl;
                            socket_.close();
                            return;
                        }
                        cerr << "[DEBUG] Input file opened, starting communication" << endl;
                        do_read();
                    } else {
                        cerr << "[!] SOCKS4 connection failed, reply code: 0x" << hex << (int)reply_[1] << dec << endl;
                        socket_.close();
                    }
                } else {
                    cerr << "[!] Error reading SOCKS reply: " << ec.message() << endl;
                    socket_.close();
                }
            });
    }

    void do_read() {
        auto self(shared_from_this());
        socket_.async_read_some(buffer(read_buffer_),
            [this, self](boost::system::error_code ec, size_t bytes_transferred) {
                if (!ec) {
                    if (bytes_transferred == 0) return;

                    // Convert received data to string
                    string received_data(read_buffer_.data(), bytes_transferred);
                    
                    output_result(received_data);
                    
                    if (received_data.find("% ") != string::npos) {
                        do_write();
                    } else {
                        do_read();
                    }
                } else {
                    socket_.close();
                }
            });
    }

    void do_write(){
        auto self(shared_from_this());

        // read new line from input file
        string line;
        getline(input, line);
        line = line + "\n";

        // Output command on screen
        output_command(line);
        
        async_write(socket_, buffer(line, line.size()),
            [this, self](boost::system::error_code ec, size_t length){
                if (!ec) {
                    do_read();
                } else {
                    cerr << "[!] Error writing to shell server: " << ec.message() << endl;
                    socket_.close();
                }
            });
    }

    void output_result(string content) {
        html_escape(content);
        string ip_port = shellserver[id].host + ":" + shellserver[id].port;
        cout << "<script>document.getElementById(\'" << ip_port << "\').innerHTML += \'" << content << "\';</script>\n" << flush;
    }

    void output_command(string content) {
        html_escape(content);
        string ip_port = shellserver[id].host + ":" + shellserver[id].port;
        cout << "<script>document.getElementById(\'" << ip_port << "\').innerHTML += \'<b>" << content << "</b>\';</script>\n" << flush;
    }

    void html_escape(string& src){
        boost::replace_all(src, "&", "&amp;");
        boost::replace_all(src, "\r", "");
        boost::replace_all(src, "\n", "&NewLine;");
        boost::replace_all(src, "\'", "&apos;");
        boost::replace_all(src, "\"", "&quot;");
        boost::replace_all(src, "<", "&lt;");
        boost::replace_all(src, ">", "&gt;");
    }
};

int main() {
    try {
        parse_query_string();
        
        // Debug: Print parsed values
        cerr << "[DEBUG] Parsed " << shellserver.size() << " shell servers:" << endl;
        for (size_t i = 0; i < shellserver.size(); i++) {
            cerr << "[DEBUG] Server " << i << ": " << shellserver[i].host 
                 << ":" << shellserver[i].port << " (file: " << shellserver[i].file << ")" << endl;
        }
        cerr << "[DEBUG] SOCKS server: " << socks_host << ":" << socks_port << endl;
        
        output_html_header();
        
        io_context io_context;

        // Create clients for each server
        for (size_t i = 0; i < shellserver.size(); i++) {
			make_shared<ShellClient>(io_context, i)->start();
		}
        
        io_context.run();
    }
    catch (exception& e) {
        cerr << "[!] Exception: " << e.what() << endl;
    }
    
    return 0;
}