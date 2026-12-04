require "yaml"
require "minitest/autorun"

class CiPermissionsTest < Minitest::Test
  def workflow(name)
    path = File.expand_path("../.github/workflows/#{name}.yml", __dir__)
    YAML.safe_load(File.read(path), filename: path, aliases: true)
  end

  def test_build_chain_never_inherits_all_secrets
    pending = ["build_all"]
    visited = []
    until pending.empty?
      name = pending.pop
      next if visited.include?(name)
      visited << name
      workflow(name).fetch("jobs").each do |job_name, job|
        refute_equal "inherit", job["secrets"], "#{name}/#{job_name} forwards all secrets"
        uses = job["uses"]
        pending << File.basename(uses, ".yml") if uses && uses.start_with?("./.github/workflows/")
      end
    end
  end

  def test_release_write_token_stays_in_the_publish_job
    release = workflow("porca_release")
    assert_equal "read", release.fetch("permissions").fetch("contents")
    writer = release.fetch("jobs").select do |_name, job|
      job.fetch("permissions", {})["contents"] == "write"
    end
    assert_equal ["publish"], writer.keys
    publish = writer.fetch("publish")
    assert_equal "prepare", publish.fetch("needs")
    steps = publish.fetch("steps")
    # The writer receives packaged files. It must never execute the built revision.
    assert_equal 2, steps.length
    assert_match(/\Aactions\/download-artifact@[0-9a-f]{40}\z/, steps[0].fetch("uses"))
    assert_equal '${{ needs.prepare.outputs.artifact }}', steps[0].fetch("with").fetch("artifact-ids")
    assert_match(/\Agh release create /, steps[1].fetch("run"))
    assert_equal '${{ github.token }}', steps[1].fetch("env").fetch("GH_TOKEN")
  end
end
