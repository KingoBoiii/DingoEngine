#pragma once
#include "DingoEngine/Graphics/GraphicsBuffer.h"

#include <nvrhi/nvrhi.h>

namespace Dingo
{

	class NvrhiGraphicsBuffer : public GraphicsBuffer
	{
	public:
		NvrhiGraphicsBuffer(const GraphicsBufferParams& params)
			: GraphicsBuffer(params)
		{}
		virtual ~NvrhiGraphicsBuffer() = default;

	public:
		virtual void Initialize() override;
		virtual void Destroy() override;
		virtual void Upload(const void* data, uint64_t size, uint64_t offset = 0ul) override;
		virtual void ReadBack(std::function<void(const std::vector<uint8_t>&)> done, uint64_t offset = 0, uint64_t size = 0) override;
		// Records the write into a list of its own and puts the buffer back into its initial state at once.
		// A frame's list goes through NvrhiCommandList::WriteBuffer, which batches that barrier.
		void Write(nvrhi::ICommandList* commandList, const void* data, uint64_t size, uint64_t offset);

	private:
		static void Write(nvrhi::ICommandList* commandList, nvrhi::IBuffer* buffer, bool padsWrites, const void* data, uint64_t size, uint64_t offset, std::vector<uint8_t>& scratch);
		// Pads (into scratch) and records the write; true when the buffer must go back to its initial state after it (#145).
		static bool RecordWrite(nvrhi::ICommandList* commandList, nvrhi::IBuffer* buffer, bool padsWrites, const void* data, uint64_t size, uint64_t offset, std::vector<uint8_t>& scratch);
		uint64_t ResolveWriteOffset(uint64_t offset) const;
		void UploadStorage(const void* data, uint64_t size, uint64_t offset);

		virtual const uint32_t GetIndexCount() const override
		{
			if (m_Params.Type == BufferType::IndexBuffer)
			{
				return static_cast<uint32_t>(m_Params.ByteSize / (m_Params.IndexFormat == IndexFormat::Uint16 ? sizeof(uint16_t) : sizeof(uint32_t)));
			}

			return 0;
		}

		virtual const void* GetResourceHandle() const override { return m_BufferHandle; }

	protected:
		nvrhi::BufferHandle m_BufferHandle;
		bool m_PadsWrites = false;
		uint64_t m_DataSize = 0;
		uint64_t m_DataOffset = 0;

		friend class NvrhiCommandList;
		friend class NvrhiPipeline;
		friend class NvrhiRenderPass;
		friend class NvrhiComputePass;
	};

}
