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

struct ShellServer {
    string host;
    string port;
    string file;
};

vector<ShellServer> shellserver;

void parse_query_string() {

    // Get query string from env var
    const char* query_string = getenv("QUERY_STRING");
    if (!query_string) {
        cout << "Content-type: text/plain\r\n\r\n";
        cout << "Error: No query string provided" << endl;
        return;
    }

    stringstream ss(query_string);
    string param;
    size_t pos;

    // QUERY STRING example:
    // h0=nplinux12.cs.nycu.edu.tw&p0=12344&f0=t1.txt&h1=nplinux12.cs.nycu.edu.tw&
    // p1=12343&f1=t2.txt&h2=&p2=&f2=&h3=&p3=&f3=&h4=&p4=&f4=

    while (getline(ss, param, '&')) {

        // QUERY STRING split by '&':
        // h0=nplinux12.cs.nycu.edu.tw  <- host
        // p0=12344                     <- port
        // f0=t1.txt                    <- file
        // ...

        pos = param.find_first_of('=');
        string host = param.substr(pos + 1);

        getline(ss, param, '&');
        pos = param.find_first_of('=');
        string port = param.substr(pos + 1);

        getline(ss, param, '&');
        pos = param.find_first_of('=');
        string file = param.substr(pos + 1);

        // Add valid server to the vector
        if (!host.empty()) {
            shellserver.push_back(ShellServer{host, port, file});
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
        "    <title>NP Project 4 Sample Console</title>"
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
            id(id){}

    void start(){
        do_resolve();
    }

private:
    tcp::resolver resolver_; // Resolve host and service used
    tcp::socket socket_; // client socket
    tcp::resolver::results_type endpoint_; // IP + port
    boost::asio::streambuf input_buffer_; // Buffer stores input
    int id; // client id
    ifstream input; // input file

    void do_resolve() {
        auto self(shared_from_this());
        resolver_.async_resolve(shellserver[id].host, shellserver[id].port,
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
                    // open file select by client
                    input.open("./test_case/" + shellserver[id].file);
                    if (!input.is_open()) {
                        cerr << "[!] " << shellserver[id].file << " open failed" << endl;
                        socket_.close();
                    }
                    do_read();
                } else {
                    cerr << "[!] Error connecting: " << ec.message() << endl;
                    socket_.close();
                }
            });
    }

    void do_read() {
        auto self(shared_from_this());
        async_read_until(socket_, input_buffer_, "% ", // '%': shell prompt prefix
            [this, self](boost::system::error_code ec, size_t bytes_transferred) {
                if (!ec) {
                    if (bytes_transferred == 0) return;

                    // Convert the buffer to a string
                    string input_str(
                        boost::asio::buffers_begin(input_buffer_.data()),
                        boost::asio::buffers_begin(input_buffer_.data()) + bytes_transferred
                    );
                    
                    // Consume the read data
                    input_buffer_.consume(bytes_transferred);
                    
                    // Output result on screen
                    output_result(input_str);

                    // Write after '%'
                    do_write();
                } else {
                    //cerr << "[!] Error reading from shell server: " << ec.message() << endl;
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