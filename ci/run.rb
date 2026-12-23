#!/usr/bin/env ruby
# Builds and tests CI configs from ci/configs.json (generated from
# ci/configs.cue by ci/gen.rb).
#
# Usage: ci/run.rb <tag>...
#
# Runs, in order, every config that has all the given tags, and stops
# at the first failure. Configs carrying an opt-in tag (e.g. i386,
# msvc) are only selected when that tag is given. With no tags, lists
# the configs. CI passes a config's full tag set, which selects
# exactly that config.
#
# Each config builds out of tree in its own ci-build/<tags> directory
# under the source dir. Note that autotools refuses to build out of
# tree when the source dir itself is configured (make distclean first).

require 'json'
require 'etc'
require 'fileutils'
require 'shellwords'

SRCDIR = File.expand_path('..', __dir__)
DATA = JSON.parse(File.read(File.join(__dir__, 'configs.json')))
CONFIGS = DATA['configs']
OPT_IN = DATA['optInTags']

def sh!(*cmd, env: {}, chdir:)
  puts "+ #{cmd.shelljoin}"
  $stdout.flush
  system(env, *cmd, chdir: chdir) or abort("FAILED: #{cmd.shelljoin}")
end

# Like sh!, but on failure retries once with retry_cmd (to tolerate
# flaky tests).
def sh_retry!(cmd, retry_cmd, env: {}, chdir:)
  puts "+ #{cmd.shelljoin}"
  $stdout.flush
  return if system(env, *cmd, chdir: chdir)
  puts "!!! failed, retrying: #{retry_cmd.shelljoin}"
  sh!(*retry_cmd, env: env, chdir: chdir)
end

# Finds an executable in PATH (honoring PATHEXT on Windows).
def which(cmd)
  exts = [''] + (ENV['PATHEXT'] || '').split(';')
  ENV['PATH'].split(File::PATH_SEPARATOR).any? do |dir|
    exts.any? do |ext|
      f = File.join(dir, cmd + ext)
      File.file?(f) && File.executable?(f)
    end
  end
end

# Bazel is usually invoked via bazelisk, which is installed under
# either name. BAZEL overrides.
def bazel_cmd
  ENV['BAZEL'] || %w[bazel bazelisk].find { |b| which(b) } or
    abort 'neither bazel nor bazelisk found in PATH (set BAZEL to override)'
end

# Bazel keeps its outputs elsewhere. Copy test logs into the config's
# build dir, where CI picks them up, and where a failed run can be
# looked at later.
def collect_bazel_logs(bazel, flags, builddir, chdir:)
  # The location depends on the flags (e.g. -c opt vs fastbuild).
  testlogs = IO.popen([bazel, 'info', *flags, 'bazel-testlogs'], chdir: chdir, &:read).strip
  return if testlogs.empty?
  FileUtils.rm_f Dir.glob(File.join(builddir, '*.log'))
  Dir.glob(File.join(testlogs, '**', 'test.log')).each do |log|
    name = log.delete_prefix(testlogs).delete_prefix('/').sub(%r{/test\.log\z}, '').tr('/', '_')
    FileUtils.cp log, File.join(builddir, "#{name}.log")
  end
end

def run_config(c)
  env = c['env']
  builddir = File.join(SRCDIR, c['builddir'])
  FileUtils.mkdir_p builddir
  numcpus = Etc.nprocessors
  morecpus = numcpus * 3
  puts "=== #{c['tags'].join(' ')} (NUMCPUS=#{numcpus} MORECPUS=#{morecpus})"

  case c['sys']
  when 'autotools'
    sh! './autogen.sh', chdir: SRCDIR unless File.exist?(File.join(SRCDIR, 'configure'))
    # Installed into for check_consumers below.
    sh! File.join(SRCDIR, 'configure'), *c['configure'],
        "--prefix=#{File.join(builddir, 'install')}", env: env, chdir: builddir
    sh! 'make', "-j#{numcpus}", env: env, chdir: builddir
    sh_retry! ['make', "-j#{morecpus}", 'check'], ['make', "-j#{morecpus}", 'recheck'],
              env: env, chdir: builddir
  when 'bazel'
    # 'configure' holds extra bazel flags. Unlike the others, this
    # builds in bazel's own output tree, not in builddir.
    bazel = bazel_cmd
    begin
      sh! bazel, 'test', *c['configure'], '--test_output=errors', '//...', env: env, chdir: SRCDIR
    ensure
      collect_bazel_logs(bazel, c['configure'], builddir, chdir: SRCDIR)
    end
  when 'cmake'
    # On Windows, build commands run with the MSVC environment set up.
    wrap = c['msvc'] ? ['ruby', File.join(SRCDIR, '.github/workflows/scripts/msvc-env.rb')] : []
    # Installed into for check_consumers below.
    sh!(*wrap, 'cmake', '-G', 'Ninja', *c['configure'],
        "-DCMAKE_INSTALL_PREFIX=#{File.join(builddir, 'install')}", SRCDIR,
        env: env, chdir: builddir)
    sh!(*wrap, 'ninja', '-v', env: env, chdir: builddir)
    if c['msvc']
      sh!('ninja', '-v', 'test', env: env.merge('CTEST_PARALLEL_LEVEL' => '12'), chdir: builddir)
    else
      sh_retry!(%w[ctest -j12 --test-dir .], %w[ctest -j12 --test-dir . --rerun-failed],
                env: env, chdir: builddir)
    end
  end

  check_consumers(c, env, builddir) if %w[autotools cmake].include?(c['sys'])

  # Ensure that notable optional features are actually built and work.
  c['expect'].each { |t| sh! "./#{t}", env: env, chdir: builddir }
  puts "=== #{c['tags'].join(' ')}: OK"
end

# Installs the autotools or cmake build, then builds and runs
# ci/consumer (a tiny downstream project) against it via find_package.
# For cmake also does it via add_subdirectory.
def check_consumers(c, env, builddir)
  wrap = c['msvc'] ? ['ruby', File.join(SRCDIR, '.github/workflows/scripts/msvc-env.rb')] : []
  prefix = File.join(builddir, 'install')
  FileUtils.rm_rf prefix
  if c['sys'] == 'autotools'
    sh!('make', 'install', env: env, chdir: builddir)
    # When cross-compiling, consumer needs the same compiler.
    host = c['configure'].grep(/\A--host=/).first&.delete_prefix('--host=')
    env = {'CC' => "#{host}-gcc", 'CXX' => "#{host}-g++"}.merge(env) if host
  else
    sh!('cmake', '--install', '.', env: env, chdir: builddir)
  end

  build_type = c['configure'].grep(/\A-DCMAKE_BUILD_TYPE=/)
  # For static builds (-DBUILD_SHARED_LIBS=OFF), omit it in
  # add_subdirectory so we also exercise the default-static path and
  # verify gperftools doesn't leak BUILD_SHARED_LIBS into the cache.
  subdir_args = c['configure'].reject { |a| a == '-DBUILD_SHARED_LIBS=OFF' }
  ways = {'find_package' => ["-DCMAKE_PREFIX_PATH=#{prefix}", *build_type]}
  if c['sys'] == 'cmake'
    # gperftools is built again, as part of consumer, with same options
    ways['add_subdirectory'] = ["-DGPERFTOOLS_SOURCE_DIR=#{SRCDIR}", *subdir_args]
  end

  # bin is for Windows DLLs
  run_env = env.merge('PATH' => [File.join(prefix, 'bin'), ENV['PATH']].join(File::PATH_SEPARATOR))
  ways.each do |name, args|
    puts "=== consumer via #{name}"
    dir = File.join(builddir, "consumer-#{name}")
    FileUtils.rm_rf dir
    FileUtils.mkdir_p dir
    sh!(*wrap, 'cmake', '-G', 'Ninja', *args, File.join(SRCDIR, 'ci/consumer'), env: run_env, chdir: dir)
    sh!(*wrap, 'ninja', env: run_env, chdir: dir)
    sh!(File.join(dir, 'consumer'), env: run_env, chdir: dir)
  end
end

if ARGV.empty?
  puts "usage: #{$0} <tag>...\nconfigs:"
  CONFIGS.each { |c| puts "  #{c['tags'].join(' ')}" }
  puts "opt-in tags (must be given to select): #{OPT_IN.join(' ')}"
  exit 2
end

selected = CONFIGS.select do |c|
  (ARGV - c['tags']).empty? && ((c['tags'] & OPT_IN) - ARGV).empty?
end
abort "no config has all of: #{ARGV.join(' ')}" if selected.empty?
selected.each { |c| run_config(c) }
