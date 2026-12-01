#ifndef FOO_RESOLVING_DIAGNOSTICS_HPP
#define FOO_RESOLVING_DIAGNOSTICS_HPP


#include <string>
#include <vector>

#include <foo/resolver.hpp>


namespace foo::resolving
{
    class Diagnostics
    {
    public:
        Diagnostics(std::vector<ResolveError>& errors, std::vector<ResolveWarning>& warnings)
            : _errors(errors), _warnings(warnings) {}

        void error(int file, SourceSpan span, std::string message) { _errors.push_back({std::move(message), file, span}); }
        void warn(int file, SourceSpan span, std::string message)  { _warnings.push_back({std::move(message), file, span}); }

    private:
        std::vector<ResolveError>& _errors;
        std::vector<ResolveWarning>& _warnings;
    };
}


#endif //FOO_RESOLVING_DIAGNOSTICS_HPP
