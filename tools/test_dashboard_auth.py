"""Execute production request authorization and route registration with host adapters."""
import pathlib
import re
import subprocess
import tempfile
import unittest

SOURCE = pathlib.Path(__file__).resolve().parents[1] / 'web_dashboard.cpp'


class DashboardAuthTest(unittest.TestCase):
    def test_authorization_and_routes(self):
        source = SOURCE.read_text()
        authorization = source[source.index('bool authorizeRequest('):source.index('\nconst char* jsonBool')]
        routes = source[source.index('  auto registerRoute ='):source.rindex('\n}')]
        handlers = set(re.findall(r'HTTP_(?:GET|POST), (handle\w+)', routes))
        program = r'''
#include <cassert>
#include <functional>
#include <map>
#include <string>
#include <utility>
using String = std::string;
enum HTTPMethod { HTTP_GET, HTTP_POST };
const int DIGEST_AUTH = 1;
struct WebServer {
  HTTPMethod verb = HTTP_GET;
  bool credentials = false;
  int challenges = 0, authChecks = 0, status = 0;
  String token;
  std::map<std::pair<String, HTTPMethod>, std::function<void()>> routes;
  bool authenticate(const char*, const char*) { ++authChecks; return credentials; }
  void requestAuthentication(int, const char*) { ++challenges; status = 401; }
  HTTPMethod method() { return verb; }
  String header(const char*) { return token; }
  void send(int code, const char*, const char*) { status = code; }
  void sendHeader(const char*, const char*) {}
  void on(const char* path, HTTPMethod method, std::function<void()> handler) {
    routes[{path, method}] = handler;
  }
};
WebServer server;
WebServer* gServer = &server;
String gAdminPassword = "secret", gRequestToken = "current-token";
int handled = 0;
'''
        program += authorization
        program += '\n'.join(f'void {handler}() {{ ++handled; }}' for handler in handlers)
        program += '\nvoid configure(WebServer& server) {\n' + routes + '\n}\n'
        program += r'''
int main() {
  configure(server);
  const std::map<String, bool> expected = {
    {"/", false}, {"/data", false}, {"/set-dough-probe", false}, {"/save-config", true},
    {"/new-ntfy-topic", true}, {"/save-home-assistant", true},
    {"/set-profile-target", false}, {"/set-recipe-target", false},
    {"/set-empty", false}, {"/set-start", false}, {"/pause-proof", false},
    {"/resume-proof", false}, {"/finish-proof", false}, {"/complete-event", false},
    {"/rebaseline", false}, {"/rate-outcome", false}, {"/skip-outcome", false},
    {"/reset-learned-targets", false}, {"/reset-proof", false},
    {"/use-calibration-profile", false}, {"/reset-setup", true}, {"/test-ntfy", false}
  };
  assert(server.routes.size() == expected.size());
  for (const auto& route : server.routes) {
    const bool admin = expected.at(route.first.first);
    server.verb = route.first.second;
    for (bool credentials : {false, true}) {
      for (const String& token : {String(""), String("stale"), gRequestToken}) {
        server.credentials = credentials;
        server.token = token;
        server.challenges = server.authChecks = server.status = handled = 0;
        route.second();
        const bool validToken = server.verb != HTTP_POST || token == gRequestToken;
        assert(handled == (validToken && (!admin || credentials) ? 1 : 0));
        assert(server.challenges == (validToken && admin && !credentials ? 1 : 0));
        assert(server.authChecks == (validToken && admin ? 1 : 0));
        if (!validToken) assert(server.status == 403);
      }
    }
  }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            cpp = pathlib.Path(tmp) / 'auth.cpp'
            binary = pathlib.Path(tmp) / 'auth'
            cpp.write_text(program)
            subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-pedantic', str(cpp), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()
