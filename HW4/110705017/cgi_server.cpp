#include <iostream>
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <boost/asio.hpp>
#include <boost/algorithm/string.hpp>
#include <boost/format.hpp>
#include <boost/bind/bind.hpp>
#include <boost/enable_shared_from_this.hpp>
#include <boost/shared_ptr.hpp>
#include <boost/make_shared.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/filesystem.hpp>

using namespace std;
using namespace boost::asio;
using namespace boost::asio::ip;

// Structure to hold shell server information
struct ShellServer {
    string host;
    string port;
    string file;
};

// Forward declaration of Session class
class Session;

// Shell client class for connecting to remote servers
class ShellClient : public enable_shared_from_this<ShellClient> {
public:
    ShellClient(io_context& io_context, int id, const ShellServer& server, shared_ptr<Session> session) 
        : resolver_(io_context), 
          socket_(io_context), 
          id_(id),
          server_(server),
          session_(session) {}

    void start() {
        do_resolve();
    }

private:
    tcp::resolver resolver_;
    tcp::socket socket_;
    tcp::resolver::results_type endpoint_;
    boost::asio::streambuf input_buffer_;
    int id_;
    ShellServer server_;
    shared_ptr<Session> session_;
    ifstream input_file_;

    void do_resolve() {
        auto self(shared_from_this());
        resolver_.async_resolve(server_.host, server_.port,
            [this, self](boost::system::error_code ec, tcp::resolver::results_type result) {
                if (!ec) {
                    endpoint_ = result;
                    do_connect();
                } else {
                    cerr << "[!] Error resolving: " << ec.message() << endl;
                }
            });
    }

    void do_connect() {
        auto self(shared_from_this());
        async_connect(socket_, endpoint_,
            [this, self](boost::system::error_code ec, tcp::endpoint) {
                if (!ec) {
                    // Open the test case file
                    input_file_.open("./test_case/" + server_.file);
                    if (!input_file_.is_open()) {
                        cerr << "[!] " << server_.file << " open failed" << endl;
                        return;
                    }
                    do_read();
                } else {
                    cerr << "[!] Error connecting to shell server: " << ec.message() << endl;
                }
            });
    }

    void do_read() {
        auto self(shared_from_this());
        async_read_until(socket_, input_buffer_, "% ",
            [this, self](boost::system::error_code ec, size_t bytes_transferred) {
                if (!ec) {
                    if (bytes_transferred == 0) return;

                    // Convert the buffer to a string
                    string data(
                        boost::asio::buffers_begin(input_buffer_.data()),
                        boost::asio::buffers_begin(input_buffer_.data()) + bytes_transferred
                    );
                    
                    // Consume the read data
                    input_buffer_.consume(bytes_transferred);
                    
                    // Output result on screen
                    output_result(data);

                    // Write command to shell server
                    do_write();
                } else if (ec != boost::asio::error::eof) {
                    cerr << "[!] Error reading from shell server: " << ec.message() << endl;
                }
            });
    }

    void do_write() {
        auto self(shared_from_this());

        // Read next line from test case file
        string line;
        if (getline(input_file_, line)) {
            line += "\n";
            
            // Output command on screen
            output_command(line);
            
            async_write(socket_, buffer(line),
                [this, self](boost::system::error_code ec, size_t) {
                    if (!ec) {
                        do_read();
                    } else {
                        cerr << "[!] Error writing to shell server: " << ec.message() << endl;
                    }
                });
        }
    }

    // Forward declarations for the output functions
    void output_result(const string& content);
    void output_command(const string& content);

    string html_escape(const string& src) {
        string result = src;
        boost::replace_all(result, "&", "&amp;");
        boost::replace_all(result, "\r", "");
        boost::replace_all(result, "\n", "&NewLine;");
        boost::replace_all(result, "'", "&apos;");
        boost::replace_all(result, "\"", "&quot;");
        boost::replace_all(result, "<", "&lt;");
        boost::replace_all(result, ">", "&gt;");
        return result;
    }
};

// Session class to handle HTTP connections
class Session : public enable_shared_from_this<Session> {
public:
    Session(tcp::socket socket, io_context& io_context, const string& server_addr, int server_port)
        : socket_(move(socket)),
          io_context_(io_context),
          server_addr_(server_addr),
          server_port_(server_port) {
            
        // Get client endpoint information
        try {
            tcp::endpoint remote_endpoint = socket_.remote_endpoint();
            client_addr_ = remote_endpoint.address().to_string();
            client_port_ = remote_endpoint.port();
        } catch (const system_error& e) {
            cerr << "[!] Error getting remote endpoint: " << e.what() << endl;
            client_addr_ = "unknown";
            client_port_ = 0;
        }
    }

    void start() {
        read_header();
    }

    // Method to write data to the HTTP client socket
    void write_to_client(const string& data) {
        auto self(shared_from_this());
        async_write(socket_, buffer(data),
            [this, self](boost::system::error_code ec, size_t) {
                if (ec) {
                    cerr << "[!] Error writing to HTTP client: " << ec.message() << endl;
                }
            });
    }

private:
    tcp::socket socket_; // Client socket
    io_context& io_context_;
    boost::asio::streambuf request_buffer_; // Buffer stores request 
    map<string, string> envs_; // Environment vars
    string path_; // CGI name
    string query_string_;
    
    string server_addr_;
    int server_port_;
    string client_addr_;
    int client_port_;

    void read_header() {
        auto self(shared_from_this());
        async_read_until(socket_, request_buffer_, "\r\n\r\n",
            [this, self](boost::system::error_code ec, size_t bytes_transferred) {
                if (!ec) {
                    // Convert the buffer to a string
                    string request_str(
                        boost::asio::buffers_begin(request_buffer_.data()),
                        boost::asio::buffers_begin(request_buffer_.data()) + bytes_transferred
                    );
                    
                    // Consume the read data
                    request_buffer_.consume(bytes_transferred);
                    
                    // Parse HTTP request
                    if (parse_http_request(request_str)) {
                        handle_request();
                    } else {
                        send_error(400, "Bad Request");
                    }
                } else {
                    cerr << "[!] Error reading request: " << ec.message() << endl;
                }
            });
    }

    bool parse_http_request(const string& request_str) {
        // Split string into lines
        vector<string> lines;
        boost::split(lines, request_str, boost::is_any_of("\r\n"), boost::token_compress_on);
        
        if (lines.empty()) {
            return false;
        }
        
        // Parse request line
        vector<string> request_line_parts;
        boost::split(request_line_parts, lines[0], boost::is_any_of(" "), boost::token_compress_off);
        
        if (request_line_parts.size() < 3) {
            return false;
        }
        
        envs_["REQUEST_METHOD"] = request_line_parts[0];
        envs_["REQUEST_URI"] = request_line_parts[1];
        envs_["SERVER_PROTOCOL"] = request_line_parts[2];
        
        string uri = request_line_parts[1];
        size_t query_pos = uri.find('?');
        if (query_pos != string::npos) {
            path_ = uri.substr(0, query_pos);
            query_string_ = uri.substr(query_pos + 1);
            envs_["QUERY_STRING"] = query_string_;
        } else {
            path_ = uri;
            query_string_ = "";
            envs_["QUERY_STRING"] = "";
        }
        
        // Parse HTTP headers
        for (size_t i = 1; i < lines.size(); ++i) {
            if (lines[i].empty()) {
                break;  // End of headers
            }
            
            if (lines[i].compare(0, 5, "Host:") == 0) {
                string value = lines[i].substr(5);
                boost::trim(value);
                envs_["HTTP_HOST"] = value;
                break;
            }
        }
        
        // Set environmental variables
        envs_["SERVER_ADDR"] = server_addr_;
        envs_["SERVER_PORT"] = to_string(server_port_);
        envs_["REMOTE_ADDR"] = client_addr_;
        envs_["REMOTE_PORT"] = to_string(client_port_);
        
        return true;
    }

    void handle_request() {
        // Check if the path is either panel.cgi or console.cgi
        if (path_ == "/panel.cgi") {
            handle_panel_cgi();
        } else if (path_ == "/console.cgi") {
            handle_console_cgi();
        } else {
            send_error(404, "Not Found");
        }
    }

    void handle_panel_cgi() {
        string response = "HTTP/1.1 200 OK\r\n";
        response += "Content-type: text/html\r\n\r\n";
        
        // Get list of test case files
        vector<string> test_cases;
        try {
            const string test_case_dir = "test_case";
            boost::filesystem::path p(test_case_dir);
            boost::filesystem::directory_iterator end_itr;
            
            // Check if directory exists
            if (boost::filesystem::exists(p) && boost::filesystem::is_directory(p)) {
                for (boost::filesystem::directory_iterator itr(p); itr != end_itr; ++itr) {
                    if (boost::filesystem::is_regular_file(itr->path())) {
                        test_cases.push_back(itr->path().filename().string());
                    }
                }
            }
            // Sort the test cases
            sort(test_cases.begin(), test_cases.end());
        } catch (const exception& e) {
            cerr << "[!] Error reading test case directory: " << e.what() << endl;
        }
        
        // Create the test case menu
        string test_case_menu;
        for (const auto& test_case : test_cases) {
            test_case_menu += "<option value=\"" + test_case + "\">" + test_case + "</option>";
        }
        
        // If no test cases found, use default t1.txt through t5.txt as specified
        if (test_cases.empty()) {
            test_case_menu = R"(
                <option value="t1.txt">t1.txt</option>
                <option value="t2.txt">t2.txt</option>
                <option value="t3.txt">t3.txt</option>
                <option value="t4.txt">t4.txt</option>
                <option value="t5.txt">t5.txt</option>
            )";
        }
        
        // Create the host menu
        string host_menu;
        for (int i = 1; i <= 12; i++) {
            string host = "nplinux" + to_string(i);
            host_menu += "<option value=\"" + host + ".cs.nycu.edu.tw\">" + host + "</option>";
        }
        
        response += R"(
<!DOCTYPE html>
<html lang="en">
  <head>
    <title>NP Project 4 Panel</title>
    <link
      rel="stylesheet"
      href="https://cdn.jsdelivr.net/npm/bootstrap@4.5.3/dist/css/bootstrap.min.css"
      integrity="sha384-TX8t27EcRE3e/ihU7zmQxVncDAy5uIKz4rEkgIXeMed4M0jlfIDPvg6uqKI2xXr2"
      crossorigin="anonymous"
    />
    <link
      href="https://fonts.googleapis.com/css?family=Source+Code+Pro"
      rel="stylesheet"
    />
    <link
      rel="icon"
      type="image/png"
      href="https://cdn4.iconfinder.com/data/icons/iconsimple-setting-time/512/dashboard-512.png"
    />
    <style>
      * {
        font-family: 'Source Code Pro', monospace;
      }
    </style>
  </head>
  <body class="bg-secondary pt-5">
    <form action="console.cgi" method="GET">
      <table class="table mx-auto bg-light" style="width: inherit">
        <thead class="thead-dark">
          <tr>
            <th scope="col">#</th>
            <th scope="col">Host</th>
            <th scope="col">Port</th>
            <th scope="col">Input File</th>
          </tr>
        </thead>
        <tbody>)";

        for (int i = 0; i < 5; i++) {
            response += boost::str(boost::format(R"(
          <tr>
            <th scope="row" class="align-middle">Session %1%</th>
            <td>
              <div class="input-group">
                <select name="h%2%" class="custom-select">
                  <option></option>%3%
                </select>
                <div class="input-group-append">
                  <span class="input-group-text">.cs.nycu.edu.tw</span>
                </div>
              </div>
            </td>
            <td>
              <input name="p%2%" type="text" class="form-control" size="5" />
            </td>
            <td>
              <select name="f%2%" class="custom-select">
                <option></option>
                %4%
              </select>
            </td>
          </tr>)") % (i + 1) % i % host_menu % test_case_menu);
        }

        response += R"(
          <tr>
            <td colspan="3"></td>
            <td>
              <button type="submit" class="btn btn-info btn-block">Run</button>
            </td>
          </tr>
        </tbody>
      </table>
    </form>
  </body>
</html>)";

        auto self(shared_from_this());
        async_write(socket_, buffer(response),
            [this, self](boost::system::error_code ec, size_t) {
                if (ec) {
                    cerr << "[!] Error sending panel.cgi response: " << ec.message() << endl;
                }
            });
    }

    void handle_console_cgi() {
        vector<ShellServer> shell_servers = parse_shell_servers(query_string_);
        
        if (shell_servers.empty()) {
            send_error(400, "Bad Request - No valid shell servers specified");
            return;
        }
        
        // Send HTTP header and HTML header
        string header = "HTTP/1.1 200 OK\r\n";
        header += "Content-type: text/html\r\n\r\n";
        
        auto self(shared_from_this());
        async_write(socket_, buffer(header),
            [this, self, shell_servers](boost::system::error_code ec, size_t) {
                if (ec) {
                    cerr << "[!] Error sending HTTP header: " << ec.message() << endl;
                    return;
                }
                
                output_html_header(shell_servers);
            });
    }

    vector<ShellServer> parse_shell_servers(const string& query_string) {
        vector<ShellServer> servers;
        map<string, string> params;
        
        // Parse the query string into key-value pairs
        vector<string> pairs;
        boost::split(pairs, query_string, boost::is_any_of("&"));
        
        for (const auto& pair : pairs) {
            size_t pos = pair.find('=');
            if (pos != string::npos) {
                string key = pair.substr(0, pos);
                string value = pair.substr(pos + 1);
                params[key] = value;
            }
        }
        
        // Extract server information for up to 5 sessions
        for (int i = 0; i < 5; i++) {
            string host_key = "h" + to_string(i);
            string port_key = "p" + to_string(i);
            string file_key = "f" + to_string(i);
            
            // Check if all three parameters exist and are not empty
            if (params.find(host_key) != params.end() && !params[host_key].empty() &&
                params.find(port_key) != params.end() && !params[port_key].empty() &&
                params.find(file_key) != params.end() && !params[file_key].empty()) {
                
                servers.push_back(ShellServer{
                    params[host_key], 
                    params[port_key], 
                    params[file_key]
                });
            }
        }
        
        return servers;
    }

    void output_html_header(const vector<ShellServer>& shell_servers) {
        string th_content;
        string td_content;
        
        for (const auto& server : shell_servers) {
            string ip_port = server.host + ":" + server.port;
            th_content += "<th scope=\"col\">" + ip_port + "</th>";
            td_content += "<td><pre id=\"" + ip_port + "\" class=\"mb-0\"></pre></td>";
        }
        
        string html_header = R"(
<!DOCTYPE html>
<html lang="en">
  <head>
    <meta charset="UTF-8" />
    <title>NP Project 4 Sample Console</title>
    <link
      rel="stylesheet"
      href="https://cdn.jsdelivr.net/npm/bootstrap@4.5.3/dist/css/bootstrap.min.css"
      integrity="sha384-TX8t27EcRE3e/ihU7zmQxVncDAy5uIKz4rEkgIXeMed4M0jlfIDPvg6uqKI2xXr2"
      crossorigin="anonymous"
    />
    <link
      href="https://fonts.googleapis.com/css?family=Source+Code+Pro"
      rel="stylesheet"
    />
    <link
      rel="icon"
      type="image/png"
      href="https://cdn0.iconfinder.com/data/icons/small-n-flat/24/678068-terminal-512.png"
    />
    <style>
      * {
        font-family: 'Source Code Pro', monospace;
        font-size: 1rem !important;
      }
      body {
        background-color: #212529;
      }
      pre {
        color: #cccccc;
      }
      b {
        color: #01b468;
      }
    </style>
  </head>
  <body>
    <table class="table table-dark table-bordered">
      <thead>
        <tr>)" + th_content + R"(</tr>
      </thead>
      <tbody>
        <tr>)" + td_content + R"(</tr>
      </tbody>
    </table>
  </body>
</html>)";

        auto self(shared_from_this());
        async_write(socket_, buffer(html_header),
            [this, self, shell_servers](boost::system::error_code ec, size_t) {
                if (ec) {
                    cerr << "[!] Error sending HTML header: " << ec.message() << endl;
                    return;
                }
                
                // Connect to all shell servers
                for (size_t i = 0; i < shell_servers.size(); i++) {
                    make_shared<ShellClient>(io_context_, i, shell_servers[i], self)->start();
                }
            });
    }

    void send_error(int status_code, const string& message) {
        string status_line;
        
        switch (status_code) {
            case 400:
                status_line = "HTTP/1.1 400 Bad Request";
                break;
            case 404:
                status_line = "HTTP/1.1 404 Not Found";
                break;
            case 500:
            default:
                status_line = "HTTP/1.1 500 Internal Server Error";
                break;
        }
        
        string response = status_line + "\r\n";
        response += "Content-Type: text/html\r\n";
        response += "Content-Length: ";
        
        string body = "<html><head><title>" + to_string(status_code) + " " + message + "</title></head>"
                        + "<body><h1>" + to_string(status_code) + " " + message + "</h1></body></html>";
        
        response += to_string(body.length()) + "\r\n\r\n" + body;
        
        auto self(shared_from_this());
        async_write(socket_, buffer(response),
            [this, self](boost::system::error_code ec, size_t) {
                if (ec) {
                    cerr << "[!] Error sending error response: " << ec.message() << endl;
                }
            });
    }
};

// Now implement ShellClient output functions that were forward declared
void ShellClient::output_result(const string& content) {
    string escaped_content = html_escape(content);
    string ip_port = server_.host + ":" + server_.port;
    string script = "<script>document.getElementById('" + ip_port + "').innerHTML += '" + escaped_content + "';</script>\n";
    
    session_->write_to_client(script);
}

void ShellClient::output_command(const string& content) {
    string escaped_content = html_escape(content);
    string ip_port = server_.host + ":" + server_.port;
    string script = "<script>document.getElementById('" + ip_port + "').innerHTML += '<b>" + escaped_content + "</b>';</script>\n";
    
    session_->write_to_client(script);
}

// HTTP Server class
class CGIServer {
public:
    CGIServer(io_context& io_context, short port)
        : io_context_(io_context),
            acceptor_(io_context, tcp::endpoint(tcp::v4(), port)) {
        
        // Get server address
        tcp::endpoint local_endpoint = acceptor_.local_endpoint();
        server_addr_ = local_endpoint.address().to_string();
        server_port_ = local_endpoint.port();
        cout << "[+] CGI server started on " << server_addr_ << ":" << server_port_ << endl;
        
        // Start accepting connections
        do_accept();
    }

private:
    io_context& io_context_;
    tcp::acceptor acceptor_;
    string server_addr_;
    int server_port_;

    void do_accept() {
        acceptor_.async_accept(
            [this](boost::system::error_code ec, tcp::socket socket) {
                if (!ec) {
                    // Process the new connection
                    make_shared<Session>(move(socket), io_context_, server_addr_, server_port_)->start();
                }
                
                // Continue accepting connections
                do_accept();
            });
    }
};

int main(int argc, char* argv[]) {
    try {
        if (argc != 2) {
            cerr << "[!] Usage: cgi_server.exe [port]" << endl;
            return 1;
        }

        int port = atoi(argv[1]);
        io_context io_context;
        
        // Create and start the server
        CGIServer server(io_context, port);
        
        // Run the io_context in the main thread
        io_context.run();
    } 
    catch (exception& e) {
        cerr << "[!] Exception: " << e.what() << endl;
    }
    
    return 0;
}