#include <iostream>
#include <string>
#include <vector>
#include <fstream>
#include <cstring>
#include <memory>
#include <unistd.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <mutex>
#include <thread>
#include <csignal>
#include <boost/asio.hpp>
#include <boost/algorithm/string.hpp>

using namespace std;
using namespace boost::asio;
using namespace boost::asio::ip;

// SOCKS4 protocol constants
constexpr uint8_t SOCKS_VERSION = 4;
constexpr uint8_t CMD_CONNECT = 1;
constexpr uint8_t CMD_BIND = 2;
constexpr uint8_t REPLY_SUCCESS = 90;
constexpr uint8_t REPLY_FAILED = 91;

// SOCKS4 request structure
struct Socks4Request {
    uint8_t version;
    uint8_t command;
    uint16_t dst_port;
    uint32_t dst_ip;
    string user_id;
    string domain; // For SOCKS4A
};

// SOCKS4 reply structure
struct Socks4Reply {
    uint8_t version = 0;
    uint8_t reply;
    uint16_t dst_port; // For BIND
    uint32_t dst_ip; // For BIND
};

// Firewall rules
vector<string> firewall_connect;
vector<string> firewall_bind;

void load_firewall_rules() {
    // Default firewall rules
    firewall_connect.clear();
    firewall_bind.clear();
    for (int i = 0; i < 4; i++) {
        firewall_connect.push_back("*");
        firewall_bind.push_back("*");
    }

    // Default if file doesn't exist
    ifstream file("./socks.conf");
    if (!file.is_open()) return;
    
    string line;
    while (getline(file, line)) {
        // Skip empty lines
        if (line.empty()) continue;
        
        // Parse the line: "permit [c|b] IP"
        vector<string> parts;
        boost::split(parts, line, boost::is_any_of(" \t"), boost::token_compress_on);
        
        if (parts.size() == 3 && parts[0] == "permit" && (parts[1] == "c" || parts[1] == "b")) {
            vector<string> ip_parts;
            boost::split(ip_parts, parts[2], boost::is_any_of("."));
            
            if (parts[1] == "c") {
                firewall_connect = ip_parts;
            } else if (parts[1] == "b") {
                firewall_bind = ip_parts;
            }
        }
    }
    
    file.close();
}

class SocksSession : public enable_shared_from_this<SocksSession> {
public:
    SocksSession(tcp::socket socket, io_context& io_context)
        : io_context_(io_context),
          client_socket_(move(socket)),
          destination_socket_(io_context),
          resolver_(io_context),
          acceptor_(io_context) {
        
        try {
            // Get client information
            client_endpoint_ = client_socket_.remote_endpoint();
        } catch (const exception& e) {
            cerr << "Error getting client endpoint: " << e.what() << endl;
        }
    }

    void start() {
        read_socks_request();
    }

private:
    io_context& io_context_;
    tcp::socket client_socket_;
    tcp::socket destination_socket_;
    tcp::resolver resolver_;
    tcp::endpoint client_endpoint_;
    tcp::acceptor acceptor_;

    Socks4Request request_;
    string reply_ = "Accept";

    array<uint8_t, 1024> client_data_;
    array<uint8_t, 1024> destination_data_;
    
    void read_socks_request() {
        auto self(shared_from_this());
        client_socket_.async_read_some(buffer(client_data_),
            [this, self](boost::system::error_code ec, size_t length) {
                if (!ec) {
                    parse_socks_request(length);
                    if (reply_ == "Reject") {
                        print_log();
                        return;
                    }

                    check_firewall();
                    if (reply_ == "Reject") {
                        print_log();
                        return;
                    }

                    print_log();

                    if (request_.command == CMD_CONNECT) {
                        do_connect();
                    } else if (request_.command == CMD_BIND) {
                        do_bind();
                    }
                }
            });
    }

    void parse_socks_request(size_t length) {
        if (length < 9) { // Minimum SOCKS4 request length (9 bytes)
            reply_ = "Reject";
            send_reply(REPLY_FAILED);
            return;
        }

        // SOCKS4 REQUEST
        // | VN | CD | DSTPORT | DSTIP | USERID | NULL |
        //   1    1       2        4       var     1

        // SOCKS4A REQUEST
        // | VN | CD | DSTPORT | DSTIP | USERID | NULL | DOMAIN | NULL |
        //   1    1       2        4       var     1       var     1
        
        request_.version = client_data_[0];
        request_.command = client_data_[1];
        request_.dst_port = ntohs(*(uint16_t*)(&client_data_[2]));
        request_.dst_ip = ntohl(*(uint32_t*)(&client_data_[4]));
        
        // Extract user ID (null-terminated string)
        size_t i = 8;
        string user_id;
        while (i < length && client_data_[i] != 0) {
            user_id.push_back(client_data_[i++]);
        }
        request_.user_id = user_id;
        
        // Check for SOCKS4A domain name request (where DSTIP: 0.0.0.x)
        if ((request_.dst_ip & 0xFFFFFF00) == 0x00000000 && (request_.dst_ip & 0x000000FF) != 0) {
            
            string domain;

            // Extract domain name (null-terminated string)
            if (++i < length) {
                while (i < length && client_data_[i] != 0) {
                    domain.push_back(client_data_[i++]);
                }
                request_.domain = domain;
            }

            // Resolve dst ip
            try {
                tcp::endpoint dst_endpoint_ = resolver_.resolve(domain, to_string(request_.dst_port))->endpoint();
                request_.dst_ip = ntohl(dst_endpoint_.address().to_v4().to_uint());
            } catch (const exception& e) {
                cerr << "Error resolving domain: " << e.what() << endl;
                reply_ = "Reject";
                send_reply(REPLY_FAILED);
                return;
            }
        }
        
        // Check version
        if (request_.version != SOCKS_VERSION) {
            reply_ = "Reject";
            send_reply(REPLY_FAILED);
            return;
        }

        // Check command
        if (request_.command != CMD_CONNECT && request_.command != CMD_BIND) { 
            reply_ = "Reject";
            send_reply(REPLY_FAILED);
            return;
        }
    }

    void check_firewall() {
        // Reload firewall rules everytime when checking firewall
        load_firewall_rules();

        // Return true if can pass, false if block by firewall
        vector<string> ip_parts;
        string dst_ip_str =  to_string((request_.dst_ip >> 24) & 0xFF) + "." +
        to_string((request_.dst_ip >> 16) & 0xFF) + "." +
        to_string((request_.dst_ip >> 8) & 0xFF) + "." +
        to_string(request_.dst_ip & 0xFF);
        boost::split(ip_parts, dst_ip_str, boost::is_any_of("."));
        
        if (request_.command == CMD_CONNECT) {
            for (int i = 0; i < 4; i++) {
                if (firewall_connect[i] != "*" && firewall_connect[i] != ip_parts[i]) {
                    reply_ = "Reject";
                    send_reply(REPLY_FAILED);
                    return;
                }
            }
        }

        if (request_.command == CMD_BIND) {
            for (int i = 0; i < 4; i++) {
                if (firewall_bind[i] != "*" && firewall_bind[i] != ip_parts[i]) {
                    reply_ = "Reject";
                    send_reply(REPLY_FAILED);
                    return;
                }
            }
        }
    }

    void print_log() {
        cout << "==================================================" << endl;
        cout << "==================new connection==================" << endl;
        cout << "==================================================" << endl;
        cout << "<S_IP>: " << client_endpoint_.address().to_string() << endl;
        cout << "<S_PORT>: " << client_endpoint_.port() << endl;
        string dst_ip_str = to_string((request_.dst_ip >> 24) & 0xFF) + "." +
                           to_string((request_.dst_ip >> 16) & 0xFF) + "." +
                           to_string((request_.dst_ip >> 8) & 0xFF) + "." +
                           to_string(request_.dst_ip & 0xFF);
        cout << "<D_IP>: " << dst_ip_str << endl;
        cout << "<D_PORT>: " << to_string(request_.dst_port) << endl;
        if (request_.command == 1) {
            cout << "<Command>: CONNECT" << endl;
        } else if(request_.command == 2) {
            cout << "<Command>: BIND" << endl;
        } else {
            cout << "<Command>:" << endl;
        }
        cout << "<Reply>: " << reply_ << endl;
        cout << endl;
    }

    void do_connect() {
        auto self(shared_from_this());
        string dst_ip_str = to_string((request_.dst_ip >> 24) & 0xFF) + "." +
                to_string((request_.dst_ip >> 16) & 0xFF) + "." +
                to_string((request_.dst_ip >> 8) & 0xFF) + "." +
                to_string(request_.dst_ip & 0xFF); 

        // Resolve the destination IP and port
        resolver_.async_resolve(dst_ip_str, to_string(request_.dst_port),
            [this, self, dst_ip_str](const boost::system::error_code& ec, tcp::resolver::results_type results) {
                if (!ec) {
                    // Connect to the destination
                    destination_socket_.async_connect(*results.begin(),
                        [this, self](const boost::system::error_code& ec) {
                            if (!ec) {
                                send_reply(REPLY_SUCCESS);
                                relay_client_to_destination();
                                relay_destination_to_client();
                            } else {
                                send_reply(REPLY_FAILED);
                            }
                        });
                } else {
                    send_reply(REPLY_FAILED);
                }
            });
    }

    void do_bind() {
        auto self(shared_from_this());

        try {
            // Get the SOCKS server's IP address (the one client is connected to)
            string socks_server_ip;
            try {
                tcp::endpoint local_ep = client_socket_.local_endpoint();
                socks_server_ip = local_ep.address().to_string();
                //cout << "SOCKS Server IP: " << socks_server_ip << endl;
            } catch (const exception& e) {
                cerr << "Error getting SOCKS server IP: " << e.what() << endl;
                // Fallback to getting local IP
                socks_server_ip = "127.0.0.1";
            }

            // Create an acceptor and bind to the SOCKS server's IP
            acceptor_.open(tcp::v4());
            acceptor_.set_option(tcp::acceptor::reuse_address(true));
            
            // Bind to the same IP as the SOCKS server, with port 0 (auto-assign)
            tcp::endpoint bind_endpoint(make_address(socks_server_ip), 0);
            acceptor_.bind(bind_endpoint);
            acceptor_.listen();
            
            // Get the bound port
            tcp::endpoint bound_endpoint = acceptor_.local_endpoint();
            
            //cout << "BIND listening on: " << bound_endpoint.address().to_string() << ":" << bound_endpoint.port() << endl;
            
            // Send first reply with the bound address and port
            //cout << "BIND First Reply" << endl;
            send_bind_reply(REPLY_SUCCESS, bound_endpoint.address().to_v4().to_uint(), bound_endpoint.port());
            
            // Wait for incoming connection
            acceptor_.async_accept(destination_socket_, 
                [this, self](boost::system::error_code ec) {
                    if (!ec) {
                        // Send second reply
                        //cout << "BIND Second Reply: Accept" << endl;
                        tcp::endpoint connected_endpoint = destination_socket_.remote_endpoint();
                        //cout << "Data connection established from: " << connected_endpoint.address().to_string() << ":" << connected_endpoint.port() << endl;
                        
                        send_reply(REPLY_SUCCESS);
                        
                        // Start relaying data
                        relay_client_to_destination();
                        relay_destination_to_client();
                    } else {
                        cerr << "BIND Accept Failed: " << ec.message() << endl;
                        send_reply(REPLY_FAILED);
                    }
                });
        } catch (const exception& e) {
            cerr << "BIND error: " << e.what() << endl;
            send_reply(REPLY_FAILED);
        }
    }

    void send_reply(uint8_t reply_code) {
        Socks4Reply reply;
        reply.reply = reply_code;
        
        // Use destination socket's endpoint if connected
        if (destination_socket_.is_open()) {
            try {
                tcp::endpoint local_endpoint = destination_socket_.local_endpoint();
                reply.dst_port = htons(local_endpoint.port());
                reply.dst_ip = htonl(local_endpoint.address().to_v4().to_uint());
            } catch (const exception& e) {
                reply.dst_port = 0;
                reply.dst_ip = 0;
            }
        } else {
            reply.dst_port = 0;
            reply.dst_ip = 0;
        }
        
        auto self(shared_from_this());
        async_write(client_socket_, buffer(&reply, sizeof(reply)),
            [this, self, reply_code](boost::system::error_code ec, size_t /*length*/) {
                if (ec) {
                    client_socket_.close();
                    if (destination_socket_.is_open()) {
                        destination_socket_.close();
                    }
                }
                
                // If rejected, close the connection
                if (reply_code != REPLY_SUCCESS) {
                    client_socket_.close();
                    if (destination_socket_.is_open()) {
                        destination_socket_.close();
                    }
                }
            });
    }

    void send_bind_reply(uint8_t reply_code, uint32_t ip, uint16_t port) {
        Socks4Reply reply;
        reply.reply = reply_code;
        reply.dst_port = htons(port);
        reply.dst_ip = htonl(ip);

        //cout << "BIND Reply - IP: " << ((ip >> 24) & 0xFF) << "." << ((ip >> 16) & 0xFF) << "." << ((ip >> 8) & 0xFF) << "." << (ip & 0xFF) << ", Port: " << port << endl;
        
        auto self(shared_from_this());
        async_write(client_socket_, buffer(&reply, sizeof(reply)),
            [this, self, reply_code](boost::system::error_code ec, size_t /*length*/) {
                if (ec || reply_code != REPLY_SUCCESS) {
                    client_socket_.close();
                    acceptor_.close();
                }
            });
    }

    void relay_client_to_destination() {
        auto self(shared_from_this());
        client_socket_.async_read_some(buffer(client_data_),
            [this, self](boost::system::error_code ec, size_t length) {
                if (!ec && length > 0) {
                    async_write(destination_socket_, buffer(client_data_, length),
                        [this, self](boost::system::error_code ec, size_t /*length*/) {
                            if (!ec) {
                                relay_client_to_destination(); // Continue reading from client
                            } else {
                                close_sockets();
                            }
                        });
                } else {
                    close_sockets();
                }
            });
    }

    void relay_destination_to_client() {
        auto self(shared_from_this());
        destination_socket_.async_read_some(buffer(destination_data_),
            [this, self](boost::system::error_code ec, size_t length) {
                if (!ec && length > 0) {
                    async_write(client_socket_, buffer(destination_data_, length),
                        [this, self](boost::system::error_code ec, size_t /*length*/) {
                            if (!ec) {
                                relay_destination_to_client(); // Continue reading from destination
                            } else {
                                close_sockets();
                            }
                        });
                } else {
                    close_sockets();
                }
            });
    }

    void close_sockets() {
        if (client_socket_.is_open()) {
            client_socket_.close();
        }
        if (destination_socket_.is_open()) {
            destination_socket_.close();
        }
        if (acceptor_.is_open()) {
            acceptor_.close();
        }
    }
};

class SocksServer {
public:
    SocksServer(io_context& io_context, short port)
        : io_context_(io_context),
          acceptor_(io_context, tcp::endpoint(tcp::v4(), port)),
          signals_(io_context, SIGCHLD) {
        
        //cout << "SOCKS Server listening on port " << port << endl;
        
        // Start accepting connections
        do_accept();
        
        // Start signal handling for child processes
        handle_signals();
    }

private:
    io_context& io_context_;
    tcp::acceptor acceptor_;
    signal_set signals_;

    void do_accept() {
        acceptor_.async_accept(
            [this](boost::system::error_code ec, tcp::socket socket) {
                if (!ec) {
                    // Fork a child process to handle the connection
                    io_context_.notify_fork(boost::asio::io_context::fork_prepare);
                    pid_t pid;
                    while ((pid = fork()) == -1) {
                        if (errno == EAGAIN) {
                            wait(nullptr);
                        } else {
                            cerr << "Fork failed: " << strerror(errno) << endl;
                        }
                    }
                    
                    if (pid == 0) { // Child process
                        io_context_.notify_fork(boost::asio::io_context::fork_child);

                        // Close the acceptor in the child process
                        acceptor_.close();
                        
                        // Create and start the session
                        make_shared<SocksSession>(move(socket), io_context_)->start();
                    } else if (pid > 0) { // Parent process
                        io_context_.notify_fork(boost::asio::io_context::fork_parent);
                    }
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
    if (argc != 2) {
        cerr << "Usage: ./socks_server [port]" << endl;
        return 1;
    }
    
    try {
        int port = atoi(argv[1]);
        io_context io_context;
        
        // Create and start the SOCKS server
        SocksServer server(io_context, port);
        
        // Run the io_context in the main thread
        io_context.run();
    } catch (exception& e) {
        cerr << "Exception: " << e.what() << endl;
    }
    
    return 0;
}