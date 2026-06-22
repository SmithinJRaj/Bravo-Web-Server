#include<sys/socket.h>
#include<cstring>
#include<system_error>
#include<fcntl.h>
#include<stdexcept>
#include<utility>
#include<unistd.h>
#include<iostream>
#include<sys/epoll.h>
#include<unordered_map>
#include<memory>
#include<queue>
#include<mutex>
#include<condition_variable>
#include<functional>
#include<thread>
#include<vector>
#include<netinet/in.h>
#include<sys/sendfile.h>
#include<sys/stat.h>

class Socket
{
    int fd_;

    public:
        Socket() {
            fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
            if(fd_ < 0)  throw std::system_error(errno,std::generic_category(), "socket()");

            int optval = 1;
            if(::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval)) < 0)
            {
                ::close(fd_);
                throw std::system_error(errno,std::generic_category(), "setsockopt()");
            }

            int flag = ::fcntl(fd_,F_GETFL, 0);
            if(::fcntl(fd_, F_SETFL, flag | O_NONBLOCK) < 0)
            {
                ::close(fd_);
                throw std::system_error(errno,std::generic_category(), "fcntl()");
            }
        }

        explicit Socket(int fd) : fd_(fd) {
            if(fd_ < 0)
            {
                throw std::invalid_argument("Inavalid raw file descriptor passed to Socket wrapper");
            }
        }

        void bind_and_listen(int port) {
            struct sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(port);
            addr.sin_addr.s_addr = htonl(INADDR_ANY);

            if(::bind(fd_, (struct sockaddr*)&addr, sizeof(addr)) < 0)
            {
                throw std::system_error(errno,std::generic_category(), "bind()");
            }

            if(::listen(fd_, SOMAXCONN) < 0)
            {
                throw std::system_error(errno,std::generic_category(), "listen()");
            }

            return;
        }

        ~Socket()
        {
            if(fd_ >= 0)
            {
                ::close(fd_);
            }
        }

        Socket(const Socket&) = delete;
        Socket& operator=(const Socket&) = delete;

        Socket(Socket&& other) noexcept : fd_(std::exchange(other.fd_,-1)) {}

        int get() const {return fd_; }
};

class Epoll {
    int epoll_fd_;

public:
    Epoll() {
        epoll_fd_ = ::epoll_create1(0);
        if(epoll_fd_ < 0)
        {
            throw std::system_error(errno, std::generic_category(), "epoll_create1()");
        }
    }

    void modify_socket(int socket_fd,void* ptr, uint32_t events)
    {
        struct epoll_event ev{};
        ev.events = events;
        ev.data.ptr = ptr;

        if(::epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, socket_fd, &ev) < 0)
        {
            throw std::system_error(errno, std::generic_category(), "epoll_ctl(MOD)");
        }
    }

    ~Epoll() {
        if(epoll_fd_ >=0)
        {
            ::close(epoll_fd_);
        }
    }

    Epoll(const Epoll&) = delete;
    Epoll& operator=(const Epoll&) = delete;

    Epoll(Epoll&& other) noexcept : epoll_fd_(std::exchange(other.epoll_fd_, -1)) {}

    void add_socket(int socket_fd, void* ptr, uint32_t events)
    {
        struct epoll_event ev{};
        ev.events = events;
        ev.data.ptr = ptr;

        if(::epoll_ctl(epoll_fd_,EPOLL_CTL_ADD,socket_fd, &ev) < 0)
        {
            throw std::system_error(errno,std::generic_category(), "epoll_ctl(ADD)");
        }
    }

    int get_fd() const {return epoll_fd_; }
};

enum class HttpState
{
    READING_REQUEST_LINE,
    READING_HEADERS,
    READING_BODY,
    READY_TO_RESPOND
};

struct Connection {
    Socket socket;

    std::vector<char> read_buffer;

    HttpState state;

    size_t bytes_read_so_far;

    explicit Connection(Socket&& sock) : socket(std::move(sock)), state(HttpState::READING_REQUEST_LINE), bytes_read_so_far(0) {
        read_buffer.resize(4096);
    }
};

class TaskQueue
{
    std::queue<std::function<void()>> queue_;

    std::mutex mutex_;
    std::condition_variable cv_;
public:
    TaskQueue() = default;

    void push(std::function<void()> task)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push(std::move(task));
        cv_.notify_one();
    }

    std::function<void()> pop()
    {
        std::unique_lock<std::mutex> lock(mutex_);

        while(queue_.empty())
        {
            cv_.wait(lock);
        }

        auto task = std::move(queue_.front());
        queue_.pop();
        return task;
    }
};

class ThreadPool
{
    TaskQueue queue_;
    std::vector<std::thread> workers_;
public:
    ThreadPool(size_t threads)
    {
        for(int i = 0; i<threads; i++)
        {
            workers_.emplace_back([this]() {
                while(true)
                {
                    auto task = queue_.pop();
                    if(task)
                    {
                        task();
                    }
                }
            });
        }
    }

    void enqueue(std::function<void()> task)
    {
        queue_.push(std::move(task));
    }
};

int main()
{
    Socket my_server;
    my_server.bind_and_listen(8080);
    Epoll my_epoll;
    my_epoll.add_socket(my_server.get(),&my_server, EPOLLIN | EPOLLET);
    std::mutex map_mutex;
    std::unordered_map<int, std::shared_ptr<Connection>> active_connections;
    ThreadPool my_pool(4);
    while(true)
    {
        struct epoll_event events[64];
        int num = ::epoll_wait(my_epoll.get_fd(), events, 64, -1);
        for(int i=0; i<num; i++)
        {
            if(events[i].data.ptr == &my_server)
            {
                struct sockaddr_in client_addr{};
                socklen_t client_len = sizeof(client_addr);

                while(true)
                {

                    int client_fd = ::accept4(my_server.get(), (struct sockaddr*)&client_addr, &client_len, SOCK_NONBLOCK);
                    if(client_fd >= 0)
                    {
                        Socket client_socket(client_fd);
                        auto conn = std::make_shared<Connection>(std::move(client_socket));
                        {
                            std::lock_guard<std::mutex> lock(map_mutex);
                            active_connections[client_fd] = conn;
                        }
                        my_epoll.add_socket(client_fd,conn.get(), EPOLLIN | EPOLLET | EPOLLONESHOT);
                        std::cout << "New client conected on FD: " << client_fd << std::endl;
                    }
                    else
                    {
                        if(errno == EAGAIN || errno == EWOULDBLOCK)
                        {
                            break;
                        }

                        throw std::system_error(errno, std::generic_category(), "accept()");
                    }
                }
            }
            else
            {
                Connection * raw_conn = static_cast<Connection*>(events[i].data.ptr);
                int client_fd = raw_conn->socket.get();
                std::shared_ptr<Connection> conn_ptr;
                {
                    std::lock_guard<std::mutex> lock(map_mutex);
                    conn_ptr = active_connections[client_fd];
                }
                my_pool.enqueue([client_fd, conn_ptr,&my_epoll, &active_connections, &map_mutex]() {
                    bool disconnected = false;

                    while(true)
                    {
                        ssize_t bytes = ::read(client_fd, conn_ptr->read_buffer.data() + conn_ptr->bytes_read_so_far, conn_ptr->read_buffer.size() -  conn_ptr->bytes_read_so_far);
                        if(bytes > 0)
                        {
                            conn_ptr->bytes_read_so_far += bytes;

                            std::string_view request_text(conn_ptr->read_buffer.data(), conn_ptr->bytes_read_so_far);
                            std::cout << "Data inside Connection buffer: \n" << request_text << std::endl;
                        }
                        else if(bytes == 0)
                        {
                            std::cout << "Client on FD" << client_fd << " disconnected." << std::endl;
                            disconnected = true;
                            break;
                        }
                        else
                        {
                            if(errno == EAGAIN || errno  == EWOULDBLOCK)
                            {
                                std::string_view request_text(conn_ptr->read_buffer.data(), conn_ptr->bytes_read_so_far);

                                if(request_text.find("\r\n\r\n") != std::string_view::npos)
                                {

                                    size_t first_space = request_text.find(' ');
                                    size_t second_space = request_text.find(' ',first_space+1);
                                    std::string_view uri = request_text.substr(first_space+1,second_space - first_space -1);
                                    std::cout << "Client requested path: " << uri << std::endl;

                                    std::string body;
                                    std::string status_line = "HTTP/1.1 200 OK\r\n";
                                    std::string content_type = "Content-Type: text/html\r\n";

                                    if(uri == "/")
                                    {
                                        body = "<h1>Hello from my Custom C++ Web Server!</h1>";
                                    }
                                    else if(uri == "/api")
                                    {
                                        content_type = "Content-Type: application/json\r\n";
                                        body = "{\"status\":\"success\",\"message\":\"You hit the JSON API!\"}";
                                    }
                                    else if(uri == "/file")
                                    {
                                        int file_fd = ::open("index.html",O_RDONLY);
                                        if(file_fd < 0)
                                        {
                                            status_line = "HTTP/1.1 200 OK\r\n";
                                            body = "<h1>File not found on disk!</h1>";
                                        }
                                        else
                                        {
                                            struct stat file_stat;
                                            ::fstat(file_fd, &file_stat);
                                            off_t file_size = file_stat.st_size;

                                            std::string headers =
                                                status_line +
                                                "Content-Length: "+ std::to_string(file_size)+"\r\n"
                                                "Connection: close\r\n" + 
                                                content_type +
                                                "\r\n";

                                            ::write(client_fd, headers.data(), headers.size());


                                            ssize_t send_bytes = ::sendfile(client_fd, file_fd, NULL, file_size);

                                            if(send_bytes < 0)
                                            {
                                                std::cerr << "Sendfile failed!" << std::endl;
                                            }
                                            else
                                            {
                                                std::cout << "Zero-copied " << send_bytes << " bytes to client!" << std::endl;
                                            }
                                            
                                            ::close(file_fd);

                                            disconnected = true;
                                            break;
                                        }
                                    }
                                    else
                                    {
                                        status_line = "HTTP/1.1 404 Not Found\r\n";
                                        body = "<h1>404 - Page Not Found</h1>";
                                    }

                                    std::string response =
                                        status_line +
                                        "Content-Length: "+ std::to_string(body.size())+"\r\n"
                                        "Connection: close\r\n" + 
                                        content_type +
                                        "\r\n" +
                                        body;

                                    ::write(client_fd, response.data(), response.size());

                                    disconnected = true;
                                }
                                break;
                            }
                            throw std::system_error(errno, std::generic_category(), "read()");
                        }
                    }
                    if(disconnected)
                    {
                        std::lock_guard<std::mutex> lock(map_mutex);
                        active_connections.erase(client_fd);
                    }
                    else
                    {
                        my_epoll.modify_socket(client_fd,conn_ptr.get(), EPOLLIN | EPOLLET | EPOLLONESHOT);
                    }
                });
            }
        }
    }
}