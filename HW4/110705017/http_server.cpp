
#include <iostream>
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <cstring>
#include <algorithm>
#include <unistd.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <boost/asio.hpp>
#include <boost/algorithm/string.hpp>
#include <boost/bind/bind.hpp>
#include <boost/enable_shared_from_this.hpp>
#include <boost/shared_ptr.hpp>
#include <boost/make_shared.hpp>
#include <boost/asio/streambuf.hpp>

#define BUFFER_SIZE 8192

using namespace std;
using namespace boost::asio;
using namespace boost::asio::ip;

class Session : public enable_shared_from_this<Session> {
public:
    Session(tcp::socket socket, const string& server_addr, int server_port)
        : socket_(move(socket)),
            server_addr_(server_addr),
            server_port_(server_port) {
            
        // Get client endpoint information
        try {
            tcp::endpoint remote_endpoint = socket_.remote_endpoint();
            client_addr_ = remote_endpoint.address().to_string();
            client_port_ = remote_endpoint.port();
            //cerr << "[D] New session from " << client_addr_ << ":" << client_port_ << endl;
        } catch (const system_error& e) {
            cerr << "[!] Error getting remote endpoint: " << e.what() << endl;
            client_addr_ = "unknown";
            client_port_ = 0;
        }
    }

    void start() {
        read_header();
    }

private:
    tcp::socket socket_; // Client socket
    boost::asio::streambuf request_buffer_; // Buffer stores request 
    map<string, string> envs; // Environment vars
    string path; // Path to cgi

    string server_addr_;
    int server_port_;
    string client_addr_;
    int client_port_;

    void read_header() {
        auto self(shared_from_this());
        async_read_until(socket_, request_buffer_, "\r\n\r\n", // "\r\n\r\n": End of http header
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

        
        // request line example:
        // GET /search?q=chatgpt HTTP/1.1
        //  ^     ^        ^        ^
        // mtd   url      qstr   protocol

        // host line example:
        // Host: www.example.com
        //             ^
        //         http host
        
        // Parse request
        vector<string> request_line_parts;
        boost::split(request_line_parts, lines[0], boost::is_any_of(" "), boost::token_compress_off);
        
        if (request_line_parts.size() < 3) {
            return false;
        }
        
        envs["REQUEST_METHOD"] = request_line_parts[0];
        envs["REQUEST_URI"] = request_line_parts[1];
        envs["SERVER_PROTOCOL"] = request_line_parts[2];
        
        string uri = request_line_parts[1];
        size_t query_pos = uri.find('?');
        if (query_pos != string::npos) {
            path = uri.substr(0, query_pos);
            envs["QUERY_STRING"] = uri.substr(query_pos + 1);
        } else {
            path = uri;
            envs["QUERY_STRING"] = "";
        }
        
        for (size_t i = 1; i < lines.size(); ++i) {
            if (lines[i].empty()) {
                break;  // End of headers
            }
            
            if (lines[i].compare(0, 5, "Host:") == 0) {
                string value = lines[i].substr(5);
                boost::trim(value); // Trim whitespace
                envs["HTTP_HOST"] = value;
                break;
            }
        }
        
        // Set remaining environment variables
        envs["SERVER_ADDR"] = server_addr_;
        envs["SERVER_PORT"] = to_string(server_port_);
        envs["REMOTE_ADDR"] = client_addr_;
        envs["REMOTE_PORT"] = to_string(client_port_);
        
        return true;
    }

    void handle_request() {
        // Check if the file exists and is executable
        if (access(path.c_str() + 1, X_OK) == -1) {  // +1 to skip the leading '/'
            send_error(404, "Not Found");
            return;
        }
        
        // Send response first
        string headers = "HTTP/1.1 200 OK\r\n";
        auto self(shared_from_this());
        
        async_write(socket_, buffer(headers), 
            [this, self](boost::system::error_code ec, size_t /*length*/) {
                if (ec) {
                    cerr << "[!] Error sending HTTP headers: " << ec.message() << endl;
                    return;
                }
                
                // Fork a child process
                pid_t pid;
                while ((pid = fork()) == -1) {
                    if (errno == EAGAIN) {
                        // Too many forks, wait for any child process to release resource
                        wait(nullptr);
                    } else {
                        // Fork failed
                        cerr << "[!] Fork failed" << endl;
                        send_error(500, "Internal Server Error");
                        return;
                    }
                }
                
                if (pid == 0) { // Child process
                    // Set environment variables
                    for (const auto& env : envs) {
                        setenv(env.first.c_str(), env.second.c_str(), 1);
                        //cerr << "[D] set " << env.first << " = " << env.second << endl;
                    }

                    // Redirect stdin and stdout to the socket
                    dup2(socket_.native_handle(), STDIN_FILENO);
                    dup2(socket_.native_handle(), STDOUT_FILENO);
                    dup2(socket_.native_handle(), STDERR_FILENO);
                    socket_.close();
                    
                    // Execute the CGI program
                    string exec_path = path.substr(1);  // Remove leading '/'
                    execl(exec_path.c_str(), exec_path.c_str(), NULL);
                    
                    // If execl returns, there was an error
                    cerr << "[!] Exec failed: " << strerror(errno) << endl;
                    exit(1);
                } else { // Parent process
                    socket_.close();
                    // Close the socket in the parent process since it's now handled by the child
                    // We don't need to wait for the child since SIGCHLD handling
                    // is set up in the HTTPServer class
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
            [this, self](boost::system::error_code ec, size_t /*length*/) {
                if (ec) {
                    cerr << "[!] Error sending error response: " << ec.message() << endl;
                }
            });
    }
};

class HTTPServer {
public:
    HTTPServer(io_context& io_context, short port)
        : io_context_(io_context),
          acceptor_(io_context, tcp::endpoint(tcp::v4(), port)),
          signals_(io_context, SIGCHLD) {
        
        // Get server address
        tcp::endpoint local_endpoint = acceptor_.local_endpoint();
        server_addr_ = local_endpoint.address().to_string();
        server_port_ = local_endpoint.port();
        //cerr << "[D] HTTP server started on " << server_addr_ << ":" << server_port_ << endl;
        
        // Start accepting connections
        do_accept();
        
        // Start signal handling for child processes
        handle_signals();
    }

private:
    io_context& io_context_;
    tcp::acceptor acceptor_;
    signal_set signals_;

    string server_addr_;
    int server_port_;

    void do_accept() {
        acceptor_.async_accept(
            [this](boost::system::error_code ec, tcp::socket socket) {
                if (!ec) {
                    // Process the new connection
                    make_shared<Session>(move(socket), server_addr_, server_port_)->start();
                }
                
                // Continue accepting connections
                do_accept();
            });
    }

    void handle_signals() {
        signals_.async_wait(
            [this](const boost::system::error_code& ec, int signo) {
                if (!ec) {
                    // Reap child processes
                    int status;
                    while (waitpid(-1, &status, WNOHANG) > 0) {
                        // Child process terminated
                    }
                    
                    // Continue handling signals
                    handle_signals();
                }
            });
    }
};

int main(int argc, char* argv[]) {
    if (argc > 1) {
        try {
            int port = atoi(argv[1]);
            io_context io_context;
            
            // Create and start the server
            HTTPServer server(io_context, port);
            
            // Run the io_context in the main thread
            io_context.run();
        } catch (exception& e) {
            cerr << "[!] Exception: " << e.what() << endl;
        }
    } else {
        cerr << "[!] Usage: ./http_server [port]" << endl;
    }
    
    return 0;
}