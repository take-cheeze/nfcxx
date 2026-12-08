# frozen_string_literal: true

# Sophgo SG2002 / CV181x TPU-MLIR Compiler Command Builder, Input Validator, and PMU Parser.
#
# Ported from onnx-simplifier `onnxsim/rpc/tpu_mlir.py` into pure Ruby
# (CRuby 3.x stdlib only, zero external dependencies).

require "json"
require "shellwords"

module UopGen
  module TpuMlir
    SUPPORTED_CHIPS = %w[cv181x cv180x cv182x cv183x bm1684 bm1684x bm1688].freeze
    QUANTIZE_MODES = %w[F32 F16 BF16 INT8].freeze
    DEPLOY_OPTS = [1, 2, 3].freeze

    PMU_PATTERN = /
      cv181x_tpu_clock:\s*([0-9.]+)Mhz,\s*inferece_data:\s*([0-9.]+)MB,\s*
      inference_bw:\s*([0-9.]+)MB\/s\s+
      tdma_exe_tick:\s*([0-9]+)t,\s*tiu_exe_tick\s*:?\s*([0-9]+)t,\s*
      inference_tick\s*:?\s*([0-9]+)t\s+
      tdma_exe_percent:\s*([0-9.]+)%,\s*tiu_exe_percent:\s*([0-9.]+)%,\s*
      paralellism_percent\s*([0-9.]+)%\s+(?:[^\n]*\n)*?
      tdma_exe_ms:\s*([0-9.]+)ms,\s*tiu_exe_ms:\s*([0-9.]+)ms,\s*
      inference_ms:\s*([0-9.]+)ms
    /mx

    PMU_FIELDS = %i[
      clock_mhz data_mb bandwidth_mb_s
      tdma_ticks tiu_ticks inference_ticks
      tdma_percent tiu_percent parallelism_percent
      tdma_ms tiu_ms inference_ms
    ].freeze

    module_function

    # Validate static positive float32 inputs required by TPU-MLIR compilation.
    # Returns [input_names, input_shapes].
    def validate_static_float_inputs(graph)
      inits = (graph[:initializers] || {}).keys.each_with_object({}) { |k, h| h[k] = true }
      dtypes = graph[:dtypes] || {}
      shapes = graph[:shapes] || {}
      names = []
      out_shapes = []

      (graph[:inputs] || []).each do |name|
        next if inits[name]

        dt = (dtypes[name] || "FLOAT").to_s.upcase
        unless %w[FLOAT FLOAT32].include?(dt)
          raise ArgumentError, "TPU-MLIR requires float32 model inputs; #{name.inspect} has dtype #{dt}"
        end

        dims = shapes[name]
        if !dims.is_a?(Array) || dims.empty? || dims.any? { |d| d.nil? || d.is_a?(String) || d.to_i <= 0 }
          raise ArgumentError, "TPU-MLIR requires static positive input dimensions; #{name.inspect} has #{dims.inspect}"
        end

        names << name
        out_shapes << dims.map(&:to_i)
      end

      if names.empty? || (graph[:outputs] || []).empty?
        raise ArgumentError, "TPU-MLIR requires at least one model input and output"
      end

      [names, out_shapes]
    end

    # Build model_transform.py and model_deploy.py command-line arrays.
    def build_compile_commands(
      model_name:,
      onnx_path:,
      mlir_path:,
      cvimodel_path:,
      input_shapes:,
      chip: "cv181x",
      quantize: "BF16",
      calibration_table: nil,
      opt: nil,
      do_winograd: false,
      matmul_perchannel: false,
      python: "python3",
      model_transform: "model_transform.py",
      model_deploy: "model_deploy.py"
    )
      q = quantize.to_s.upcase
      raise ArgumentError, "unsupported quantize mode #{quantize.inspect}" unless QUANTIZE_MODES.include?(q)

      transform_cmd = [
        python, model_transform,
        "--model_name", model_name.to_s,
        "--model_def", onnx_path.to_s,
        "--input_shapes", JSON.generate(input_shapes),
        "--mlir", mlir_path.to_s
      ]

      deploy_cmd = [
        python, model_deploy,
        "--mlir", mlir_path.to_s,
        "--chip", chip.to_s,
        "--quantize", q,
        "--model", cvimodel_path.to_s
      ]

      if q == "INT8"
        if calibration_table.nil? || calibration_table.to_s.empty?
          raise ArgumentError, "INT8 TPU-MLIR compilation requires a calibration_table"
        end

        deploy_cmd.push("--calibration_table", calibration_table.to_s)
      end

      unless opt.nil?
        opt_i = Integer(opt)
        raise ArgumentError, "TPU-MLIR deploy option 'opt' must be 1, 2, or 3" unless DEPLOY_OPTS.include?(opt_i)

        deploy_cmd.push("--opt", opt_i.to_s)
      end

      deploy_cmd << "--do_winograd" if do_winograd
      deploy_cmd << "--matmul_perchannel" if matmul_perchannel

      { transform: transform_cmd, deploy: deploy_cmd }
    end

    # Build SG2002 `model_runner` shell command.
    def build_runner_command(
      remote_model:,
      remote_input:,
      remote_output:,
      count: 1,
      enable_timer: true,
      enable_pmu: false,
      runner: "/usr/bin/model_runner",
      library_dir: "/usr/bin/lib"
    )
      prefix = enable_pmu ? "TPU_ENABLE_PMU=1 " : ""
      cmd = "#{prefix}LD_LIBRARY_PATH=#{Shellwords.escape(library_dir)} " \
            "#{Shellwords.escape(runner)} --model #{Shellwords.escape(remote_model)} " \
            "--input #{Shellwords.escape(remote_input)} " \
            "--output #{Shellwords.escape(remote_output)} " \
            "--count #{Integer(count)}"
      cmd += " --enable-timer" if enable_timer
      cmd
    end

    # Parse `each run takes X.XX ms` timing from model_runner stdout.
    def parse_device_timing_s(output)
      m = output.to_s.match(/each run takes ([0-9.]+) ms/)
      m ? m[1].to_f / 1000.0 : nil
    end

    # Parse SG2002 cv181x PMU counter blocks from model_runner stdout.
    def parse_pmu(output)
      output.to_s.scan(PMU_PATTERN).map do |groups|
        PMU_FIELDS.zip(groups.map(&:to_f)).to_h
      end
    end

    def median(arr)
      s = arr.sort
      n = s.length
      return nil if n == 0

      n.odd? ? s[n / 2] : (s[n / 2 - 1] + s[n / 2]) / 2.0
    end

    # Summarize PMU samples (dropping first warmup sample if drop_warmup: true).
    def summarize_pmu(rows, drop_warmup: true)
      measured = drop_warmup ? rows.drop(1) : rows
      raise ArgumentError, "need at least #{drop_warmup ? 2 : 1} PMU sample(s)" if measured.empty?

      stats = PMU_FIELDS.each_with_object({}) do |k, h|
        h[k] = median(measured.map { |r| r[k] })
      end
      stats.merge(measured_runs: measured.length, timing_source: "SG2002 TPU PMU")
    end
  end
end
