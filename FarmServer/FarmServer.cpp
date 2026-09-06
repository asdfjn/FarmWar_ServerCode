// FarmServer.cpp

#pragma comment(lib, "ws2_32.lib")

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iostream>
#include <string>
#include <vector>
#include <map>
#include <thread>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <clocale>
#include <algorithm>
#include <ctime>
#include <random>

using namespace std;

// 게임 상태
enum class GamePhase {
    PHASE_LOBBY,
    PHASE_PLAYING,
    PHASE_GAMEOVER
};

// 게임 규칙 상수
const int INITIAL_MONEY = 600;
const int WINNING_MONEY = 5000;
const int CHICKEN_PRICE = 100, PIG_PRICE = 250, COW_PRICE = 500, DOG_PRICE = 50, FOX_PRICE = 150;
const int CHICKEN_PROFIT = 70, PIG_PROFIT = 130, COW_PROFIT = 100;
const int CHICKEN_SELL_PRICE = 50, PIG_SELL_PRICE = 130, COW_SELL_PRICE = 400;


// 플레이어 데이터 구조체
struct Player {
    SOCKET socket;
    string nickname; // UTF-8
    int money = INITIAL_MONEY;
    int chickens = 0, pigs = 0, cows = 0;
    int dogs = 0;
    int foxes = 0;
    bool turn_ended = false;
    int dogs_on_chickens = 0, dogs_on_pigs = 0, dogs_on_cows = 0;
    string pending_command;

    Player() : socket(INVALID_SOCKET), money(INITIAL_MONEY), chickens(0), pigs(0), cows(0),
        dogs(0), foxes(0), turn_ended(false), dogs_on_chickens(0),
        dogs_on_pigs(0), dogs_on_cows(0) {
    }
};

// --- 전역 변수 ---
map<int, Player> g_players;
mutex g_mutex;
int g_next_player_id = 1;
GamePhase g_current_phase = GamePhase::PHASE_LOBBY;
int g_turn_number = 1;

// --- Helper Functions ---
wstring string_to_wstring_server(const string& str) {
    if (str.empty()) return wstring();
    int len = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, NULL, 0);
    wchar_t* wbuf = new wchar_t[len];
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, wbuf, len);
    wstring wstr(wbuf);
    delete[] wbuf;
    return wstr;
}

// 브로드 캐스트 함수
void broadcast_unsafe(const string& msg) {
    for (auto const& pair : g_players) {
        send(pair.second.socket, msg.c_str(), (int)msg.length(), 0);
    }
}

void broadcast_lobby_state_unsafe() {
    string lobby_msg = "LOBBY_UPDATE|";
    for (const auto& pair : g_players) {
        lobby_msg += to_string(pair.first) + ":" + pair.second.nickname + ";";
    }
    lobby_msg += "\n";
    broadcast_unsafe(lobby_msg);
}

void broadcast_game_state_unsafe() {
    string state_msg = "UPDATE_STATE|" + to_string(g_turn_number) + "|";
    for (auto const& pair : g_players) {
        const Player& p = pair.second;
        state_msg += to_string(pair.first) + ":" + to_string(p.money) + "," + to_string(p.chickens) + "," + to_string(p.pigs) + "," + to_string(p.cows) + "," + to_string(p.dogs) + "," + to_string(p.foxes) + "," + to_string(p.turn_ended) + "," + to_string(p.dogs_on_chickens) + "," + to_string(p.dogs_on_pigs) + "," + to_string(p.dogs_on_cows) + ";";
    }
    state_msg += "\n";
    broadcast_unsafe(state_msg);
}

void print_system_message_to_console(const string& info) {
    wcout << L"SYSTEM: " << string_to_wstring_server(info) << endl;
}

// 실시간으로 자신의 상태만 업데이트하는 메시지를 전송하는 함수
void send_self_state_update_unsafe(int client_id) {
    if (!g_players.count(client_id)) return;

    const Player& p = g_players.at(client_id);
    string msg = "SELF_UPDATE|";
    // 데이터 포맷 돈,닭,돼지,소,개,여우,턴종료여부,닭개,돼지개,소개
    msg += to_string(p.money) + "," + to_string(p.chickens) + "," + to_string(p.pigs) + "," + to_string(p.cows) + "," +
        to_string(p.dogs) + "," + to_string(p.foxes) + "," + to_string(p.turn_ended) + "," + to_string(p.dogs_on_chickens) + "," +
        to_string(p.dogs_on_pigs) + "," + to_string(p.dogs_on_cows);
    msg += "\n";

    send(p.socket, msg.c_str(), (int)msg.length(), 0);
}

void handle_player_command(int client_id, const string& cmd_line) {
    stringstream ss(cmd_line);
    string command;
    ss >> command;

    try {
        lock_guard<mutex> guard(g_mutex);

        if (command == "CHAT") {
            string chat_msg;
            getline(ss, chat_msg);
            chat_msg.erase(0, chat_msg.find_first_not_of(" \t"));
            if (!chat_msg.empty() && g_players.count(client_id)) {
                string sender_info = g_players.at(client_id).nickname;
                wcout << L"CHAT: " << string_to_wstring_server(sender_info) << L": " << string_to_wstring_server(chat_msg) << endl;
                broadcast_unsafe("CHAT_RECEIVED|" + sender_info + ": " + chat_msg + "\n");
            }
            return;
        }

        if (!g_players.count(client_id)) return;
        Player& p = g_players[client_id];

        if (g_current_phase == GamePhase::PHASE_LOBBY) {
            if (command == "START_GAME") {
                if (g_players.empty() || client_id != g_players.begin()->first) return;
                g_current_phase = GamePhase::PHASE_PLAYING;
                g_turn_number = 1;
                print_system_message_to_console("게임이 시작되었습니다!");
                broadcast_unsafe("GAME_START|\n");
                broadcast_game_state_unsafe();
            }
            return;
        }

        if (g_current_phase != GamePhase::PHASE_PLAYING || p.turn_ended) return;

        string info_to_broadcast;
        bool self_update_needed = false;
        if (command == "BUY_CHICKEN" && p.money >= CHICKEN_PRICE) {
            p.money -= CHICKEN_PRICE; p.chickens++; self_update_needed = true;
        }
        else if (command == "BUY_PIG" && p.money >= PIG_PRICE) {
            p.money -= PIG_PRICE; p.pigs++; self_update_needed = true;
        }
        else if (command == "BUY_COW" && p.money >= COW_PRICE) {
            p.money -= COW_PRICE; p.cows++; self_update_needed = true;
        }
        else if (command == "BUY_DOG" && p.money >= DOG_PRICE) {
            p.money -= DOG_PRICE; p.dogs++; self_update_needed = true;
        }
        else if (command == "BUY_FOX" && p.money >= FOX_PRICE) {
            p.money -= FOX_PRICE; p.foxes++; self_update_needed = true;
        }
        else if (command == "SELL_CHICKEN" && p.chickens > 0) {
            p.money += CHICKEN_SELL_PRICE; p.chickens--; self_update_needed = true;
        }
        else if (command == "SELL_PIG" && p.pigs > 0) {
            p.money += PIG_SELL_PRICE; p.pigs--; self_update_needed = true;
        }
        else if (command == "SELL_COW" && p.cows > 0) {
            p.money += COW_SELL_PRICE; p.cows--; self_update_needed = true;
        }
        else if (command == "PLACE_DOG_CHICKEN" && p.dogs > 0) {
            p.dogs--; p.dogs_on_chickens++; self_update_needed = true;
        }
        else if (command == "PLACE_DOG_PIG" && p.dogs > 0) {
            p.dogs--; p.dogs_on_pigs++; self_update_needed = true;
        }
        else if (command == "PLACE_DOG_COW" && p.dogs > 0) {
            p.dogs--; p.dogs_on_cows++; self_update_needed = true;
        }
        else if (command == "END_TURN") {
            getline(ss, p.pending_command);
            p.pending_command.erase(0, p.pending_command.find_first_not_of(" \t"));

            p.turn_ended = true;
            info_to_broadcast = p.nickname + "님이 턴을 종료했습니다.";
            print_system_message_to_console(info_to_broadcast);
            broadcast_game_state_unsafe();

            bool all_ended = true;
            for (auto const& pair : g_players) { if (!pair.second.turn_ended) { all_ended = false; break; } }

            if (all_ended && !g_players.empty()) {
                print_system_message_to_console("모든 플레이어가 턴을 종료했습니다. 결과를 정산합니다.");

                for (auto& attacker_pair : g_players) {
                    Player& attacker = attacker_pair.second;
                    if (attacker.pending_command.empty()) continue;

                    stringstream attack_ss(attacker.pending_command);
                    string keyword, target_id_str, animal_str, count_str;
                    while (attack_ss >> keyword) {
                        if (keyword == "ATTACK") {
                            attack_ss >> target_id_str >> animal_str >> count_str;
                            int target_id = stoi(target_id_str);
                            int fox_count = stoi(count_str);

                            if (attacker.foxes >= fox_count && g_players.count(target_id) && target_id != attacker_pair.first) {
                                Player& target = g_players.at(target_id);
                                int defending_dogs = 0;
                                int* target_animal_count = nullptr, * attacker_animal_count = nullptr, * defending_dogs_ptr = nullptr;
                                if (animal_str == "COW") { defending_dogs = target.dogs_on_cows; target_animal_count = &target.cows; attacker_animal_count = &attacker.cows; defending_dogs_ptr = &target.dogs_on_cows; }
                                else if (animal_str == "PIG") { defending_dogs = target.dogs_on_pigs; target_animal_count = &target.pigs; attacker_animal_count = &attacker.pigs; defending_dogs_ptr = &target.dogs_on_pigs; }
                                else if (animal_str == "CHICKEN") { defending_dogs = target.dogs_on_chickens; target_animal_count = &target.chickens; attacker_animal_count = &attacker.chickens; defending_dogs_ptr = &target.dogs_on_chickens; }

                                if (target_animal_count) {
                                    int blocked_foxes = min(fox_count, defending_dogs);
                                    int successful_foxes = fox_count - blocked_foxes;
                                    int stolen_animals = min(successful_foxes, *target_animal_count);
                                    attacker.foxes -= blocked_foxes;
                                    *defending_dogs_ptr -= blocked_foxes;
                                    *target_animal_count -= stolen_animals;
                                    *attacker_animal_count += stolen_animals;
                                }
                            }
                        }
                    }
                    attacker.pending_command.clear();
                }

                g_turn_number++;
                print_system_message_to_console("새 턴을 시작합니다. (현재 " + to_string(g_turn_number) + "턴)");
                //질병 시스템
                if (g_turn_number > 1 && g_turn_number % 2 == 0) {
                    int event_chance = rand() % 100;
                    string event_message;

                    if (event_chance < 45) {
                        event_message = "[WARNING!] The Chicken disease is here";
                        for (auto& pair : g_players) { pair.second.chickens = 0; }
                    }
                    else if (event_chance < 70) {
                        event_message = "[WARNING!] The Pig disease is here";
                        for (auto& pair : g_players) { pair.second.pigs = 0; }
                    }
                    else if (event_chance < 80) {
                        event_message = "[WARNING!] The Cow disease is here";
                        for (auto& pair : g_players) { pair.second.cows = 0; }
                    }
                    else {
                        event_message = "[WARNING!] Peaceful days are continuing...";
                    }
                    print_system_message_to_console(event_message);
                    broadcast_unsafe("CHAT_RECEIVED|" + event_message + "\n");
                }


                for (auto& pair : g_players) {
                    Player& player_to_update = pair.second;
                    int profit = (player_to_update.chickens * CHICKEN_PROFIT) + (player_to_update.pigs * PIG_PROFIT) + (player_to_update.cows * COW_PROFIT);
                    player_to_update.money += profit;
                    player_to_update.turn_ended = false;
                    if (player_to_update.money >= WINNING_MONEY) {
                        g_current_phase = GamePhase::PHASE_GAMEOVER;
                        broadcast_unsafe("GAME_OVER|" + to_string(pair.first) + "\n");
                        break;
                    }
                }
                broadcast_game_state_unsafe();
            }
        }

        // 턴 진행 중에는 자신의 상태만 업데이트하는 메시지를 보내기
        if (self_update_needed) {
            send_self_state_update_unsafe(client_id);
        }
    }
    catch (const std::exception& e) {
        wcout << L"[ERROR] Handle command failed: " << e.what() << endl;
    }
}


void handle_client(SOCKET client_socket, int client_id) {
    {
        lock_guard<mutex> guard(g_mutex);
        g_players[client_id].socket = client_socket;
        g_players[client_id].nickname = "Player " + to_string(client_id);

        string assign_msg = "ASSIGN_ID|" + to_string(client_id) + "\n";
        send(client_socket, assign_msg.c_str(), (int)assign_msg.length(), 0);
    }
    wcout << L"Player " << client_id << L" connected." << endl;

    {
        lock_guard<mutex> guard(g_mutex);
        print_system_message_to_console("Player " + to_string(client_id) + "님이 참가했습니다.");
        broadcast_lobby_state_unsafe();
    }

    char buffer[4096];
    string recv_buffer;
    int bytes_received;

    while ((bytes_received = recv(client_socket, buffer, sizeof(buffer), 0)) > 0) {
        recv_buffer.append(buffer, bytes_received);
        size_t newline_pos;
        while ((newline_pos = recv_buffer.find('\n')) != string::npos) {
            string command = recv_buffer.substr(0, newline_pos);
            recv_buffer.erase(0, newline_pos + 1);
            if (!command.empty()) {
                handle_player_command(client_id, command);
            }
        }
    }

    // 연결 끊겼을 때
    {
        lock_guard<mutex> guard(g_mutex);
        string nickname_on_disconnect;
        if (g_players.count(client_id)) {
            nickname_on_disconnect = g_players.at(client_id).nickname;
            g_players.erase(client_id);
        }

        if (g_players.empty() && g_current_phase != GamePhase::PHASE_LOBBY) {
            wcout << L"All players disconnected. Resetting to lobby." << endl;
            g_current_phase = GamePhase::PHASE_LOBBY;
            g_next_player_id = 1;
        }
        else {
            if (!nickname_on_disconnect.empty()) {
                print_system_message_to_console(nickname_on_disconnect + "님이 게임에서 나갔습니다.");

                if (g_current_phase == GamePhase::PHASE_PLAYING && g_players.size() == 1) {
                    int winner_id = g_players.begin()->first;
                    g_current_phase = GamePhase::PHASE_GAMEOVER;
                    print_system_message_to_console(g_players.at(winner_id).nickname + "님이 마지막 생존자로 승리했습니다!");
                    broadcast_unsafe("GAME_OVER|" + to_string(winner_id) + "\n");
                }

                if (g_current_phase == GamePhase::PHASE_LOBBY) broadcast_lobby_state_unsafe();
                else broadcast_game_state_unsafe();
            }
        }
    }
    closesocket(client_socket);
    wcout << L"Player " << client_id << L" disconnected." << endl;
}


int main() {
    _wsetlocale(LC_ALL, L"Korean");
    srand((unsigned int)time(NULL));

    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        wcerr << L"WSAStartup failed." << endl; return 1;
    }

    SOCKET listen_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_socket == INVALID_SOCKET) {
        wcerr << L"Socket creation failed." << endl; WSACleanup(); return 1;
    }

    char opt = 1;
    setsockopt(listen_socket, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in server_addr;
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(9000);

    if (bind(listen_socket, (SOCKADDR*)&server_addr, sizeof(server_addr)) == SOCKET_ERROR) {
        wcerr << L"Bind failed. Error: " << WSAGetLastError() << endl;
        wcerr << L"포트 9000이 다른 프로그램에서 사용 중인지 확인하세요." << endl;
        closesocket(listen_socket); WSACleanup(); system("pause"); return 1;
    }

    if (listen(listen_socket, SOMAXCONN) == SOCKET_ERROR) {
        wcerr << L"Listen failed." << endl; closesocket(listen_socket); WSACleanup(); return 1;
    }

    wcout << L"서버가 9000 포트에서 대기 중입니다..." << endl;

    while (true) {
        SOCKET client_socket = accept(listen_socket, NULL, NULL);
        if (client_socket == INVALID_SOCKET) {
            wcerr << L"Accept failed." << endl; continue;
        }

        lock_guard<mutex> guard(g_mutex);
        if (g_players.size() < 4 && g_current_phase == GamePhase::PHASE_LOBBY) {
            int client_id = g_next_player_id++;
            thread(handle_client, client_socket, client_id).detach();
        }
        else {
            const char* msg = (g_current_phase != GamePhase::PHASE_LOBBY) ? "CHAT_RECEIVED|[알림] 게임이 이미 시작되어 참여할 수 없습니다.\n" : "CHAT_RECEIVED|[알림] 게임이 꽉 찼습니다. 접속할 수 없습니다.\n";
            send(client_socket, msg, (int)strlen(msg), 0);
            closesocket(client_socket);
        }
    }

    closesocket(listen_socket);
    WSACleanup();
    return 0;
}
